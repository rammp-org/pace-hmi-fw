#include "rtps_comms.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <tuple>

#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_eth.h"
#include "esp_eth_mac_w5500.h"
#include "esp_eth_netif_glue.h"
#include "esp_eth_phy_w5500.h"
#include "esp_event.h"
#include "esp_heap_caps.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "lwip/ip_addr.h"
#include "ping/ping_sock.h"

#include "health.hpp"
#include "hmi_estop.hpp"
#include "logger.hpp"
#include "rtps/utils/Diagnostics.hpp"
#include "rtps_participant.hpp"
#include "rtps_pubsub.hpp"
#include "task.hpp"

using namespace std::chrono_literals;
using Rtps = espp::RtpsParticipant;
template <class T> using Publisher = std::unique_ptr<espp::Publisher<T>>;

namespace {

// W5500 on the M5-Bus SPI lines, CS/INT on spare header GPIOs (GPIO52 stays free for the twist pot)
constexpr spi_host_device_t kSpiHost = SPI2_HOST;
constexpr gpio_num_t kPinSck = GPIO_NUM_5;
constexpr gpio_num_t kPinMosi = GPIO_NUM_18;
constexpr gpio_num_t kPinMiso = GPIO_NUM_19;
constexpr gpio_num_t kPinCs = GPIO_NUM_45;
constexpr gpio_num_t kPinInt = GPIO_NUM_4;
constexpr int kSpiClockMhz = 20;   // W5500 max is 33; 20 tolerates jumper wires
constexpr int kRxPollPeriodMs = 0; // 0 = RX on the INT line; N = poll every N ms (rules out INT)

constexpr auto kHeartbeatPeriod = 2s; // bench counter on rammp::kHmiCounter
constexpr uint32_t kHealthEveryBeats = 5; // the health record, every 10 s
constexpr auto kHealthLineGap = 20ms;     // lets the 115200 baud console drain a line
constexpr int64_t kMibStatusTimeoutUs =
    std::chrono::duration_cast<std::chrono::microseconds>(rammp::kMibStatusTimeout).count();
constexpr int64_t kDiagRateWindowUs = 4'000'000;

espp::Logger logger({.tag = "rtps_comms", .level = espp::Logger::Verbosity::INFO});

// Link state: the event handlers, the RTPS task and the LVGL poll all touch these.
std::atomic<bool> eth_failed{false};
std::atomic<bool> link_up{false};
std::atomic<bool> got_ip{false};
std::atomic<bool> peer_matched{false};    // a latch: espp only reports "matched"
std::atomic<bool> endpoints_ready{false}; // every publisher below exists
std::atomic<rammp::DriveProfile> last_profile{
    rammp::DriveProfile::NORMAL};       // for the e-stop DISABLE
std::atomic<int64_t> last_status_us{0}; // last MibStatus, esp_timer time; 0 = never
// The address RTPS starts on. The IP event handler writes them until the participant
// exists (participant_ip != 0) and never after, so past that point they say what RTPS is
// bound to; lease_mutex covers the hand-over.
std::mutex lease_mutex;
std::string ip_address;
esp_netif_ip_info_t ip_info{};
esp_netif_ip_info_t latest_lease{};      // what DHCP gave last, whole; under lease_mutex
std::atomic<uint32_t> participant_ip{0}; // IPv4, network order; 0 = no participant yet
std::atomic<uint32_t> lease_ip{0};       // latest_lease's address

// What restart_on_new_lease() needs to know the chair is not being driven from here.
std::atomic<int64_t> stick_moved_us{0}; // last off-centre stick sample sent; 0 = never
// When the HMI last asked for more than IDLE (ENABLE, AUTONOMOUS, SHARED, push assist);
// 0 = it has not, or the ask is over: a DISABLE went out since, or the MIB has reported
// IDLE with kDriveAnswerUs to act on the ask behind it (it refused, or stopped by itself).
std::atomic<int64_t> drive_asked_us{0};
constexpr int64_t kDriveAnswerUs = 2'000'000;
std::atomic<bool> mib_idle{true}; // the last MibStatus said IDLE, or none has come

std::unique_ptr<Rtps> participant;
std::unique_ptr<espp::Task> heartbeat_task;

// HMI -> MCB / PC
Publisher<rammp::UInt32> counter_pub;
Publisher<rammp::XYTwist> joystick_pub;
Publisher<rammp::SeatCommand> seat_pub;
Publisher<rammp::DriveCommand> drive_pub;
Publisher<rammp::MotorJog> motor_jog_pub;
Publisher<rammp::SelfTestReport> report_pub;
Publisher<rammp::XYTwist> seat_stick_pub;   // SeatControlScreen, Seat; may be null
Publisher<rammp::XYTwist> swivel_stick_pub; // SeatControlScreen, Swivel; may be null

// The health record (health.hpp) for a soak: one line of text per sample, on a topic of
// its own that nothing on the robot reads. std_msgs/String, so
// `ros2 topic echo /hardening_test/hmi_health std_msgs/msg/String` prints it.
struct HealthLine {
  std::string data;
};
constexpr rammp::Topic<HealthLine> kHealth{"rt/hardening_test/hmi_health",
                                           "std_msgs::msg::dds_::String_"};
Publisher<HealthLine> health_pub; // may be null

std::function<void(float)> brightness_handler;
std::function<void(const rammp::MibStatus &)> mib_status_handler;
std::function<void(const rammp::Diagnostics &)> diagnostics_handler;
std::function<void(const rammp::Motors &)> motors_handler;
std::function<void(uint8_t)> selftest_run_handler;
std::function<void(uint16_t, int)> selftest_pong_handler;

// Arrival statistics: written on the RTPS task, read by the LVGL and self-test tasks.
std::mutex stats_mutex;
RtpsMcbStats mcb_stats;
uint8_t mcb_last_seq = 0;
constexpr size_t kDiagArrivals = 8;
int64_t diag_arrival_us[kDiagArrivals] = {};
uint32_t diag_arrival_total = 0;

///////////////////////////////////////////////////////////////////////////////
// Typed endpoints: espp serializes every message (XCDR1)

// The topic fixes the message type: a publisher or handler for the wrong one does not compile.
template <class T> Publisher<T> make_publisher(const rammp::Topic<T> &topic) {
  auto pub = std::make_unique<espp::Publisher<T>>(
      *participant,
      typename espp::Publisher<T>::Config{.topic = topic.name, .type_name = topic.type});
  if (!pub->is_valid()) {
    logger.error("Could not add writer '{}' (CONFIG_RTPS_LIMIT_* in sdkconfig.defaults)",
                 topic.name);
    return nullptr;
  }
  return pub;
}

// The reader lives on the participant, so the Subscriber object itself can go.
template <class T> bool subscribe(const rammp::Topic<T> &topic, void (*on_msg)(const T &)) {
  const espp::Subscriber<T> sub(
      *participant, {.topic = topic.name, .type_name = topic.type, .on_message = on_msg});
  if (!sub.is_valid()) {
    logger.error("Could not add reader '{}' (CONFIG_RTPS_LIMIT_* in sdkconfig.defaults)",
                 topic.name);
  }
  return sub.is_valid();
}

// Quiet until the endpoints exist and a peer has matched: no one to send to yet.
template <class T> bool publish(const Publisher<T> &pub, const T &msg) {
  return endpoints_ready && peer_matched && pub && pub->publish(msg);
}

// PC -> HMI bench command. The self test's run and pong ride it, tagged in the top nibble.
void on_command(const rammp::UInt32 &msg) {
  const uint32_t v = msg.data;
  const rammp::SelfTestTag tag = rammp::tag_of(v);
  if (tag == rammp::SelfTestTag::RUN) {
    logger.info("Self-test run {} requested", v & 0xFFu);
    if (selftest_run_handler) {
      selftest_run_handler(static_cast<uint8_t>(v & 0xFFu));
    }
  } else if (tag == rammp::SelfTestTag::PONG || tag == rammp::SelfTestTag::PING) {
    const int peer_rx = tag == rammp::SelfTestTag::PONG ? static_cast<int>((v >> 16) & 0xFFFu) : -1;
    if (selftest_pong_handler) {
      selftest_pong_handler(static_cast<uint16_t>(v & 0xFFFFu), peer_rx); // PING back = echo
    }
  } else {
    logger.info("Command/echo: {}", v);
  }
}

void on_brightness(const rammp::UInt32 &msg) {
  const float percent = std::min(static_cast<float>(msg.data), 100.0f);
  logger.info("Brightness command: {:.0f}%", percent);
  if (brightness_handler) {
    brightness_handler(percent);
  }
}

void note_mcb_status(int64_t now_us, uint8_t seq) {
  std::lock_guard<std::mutex> lock(stats_mutex);
  if (mcb_stats.samples > 0) {
    mcb_stats.max_gap_us = std::max(mcb_stats.max_gap_us, now_us - mcb_stats.last_us);
    const auto step = static_cast<uint8_t>(seq - mcb_last_seq);
    if (step > 1 && step < 64) { // a big jump is a restarted MCB, not a loss
      mcb_stats.lost += step - 1u;
    }
  } else {
    mcb_stats.first_us = now_us;
  }
  mcb_stats.samples++;
  mcb_stats.last_us = now_us;
  mcb_last_seq = seq;
}

void on_mib_status(const rammp::MibStatus &s) {
  const int64_t now = esp_timer_get_time();
  last_status_us = now; // liveness, stamped before a slow handler can age it
  mib_idle = s.system_state == rammp::MibSystemState::IDLE;
  if (int64_t asked = drive_asked_us; mib_idle && asked != 0 && now - asked > kDriveAnswerUs) {
    drive_asked_us.compare_exchange_strong(asked, 0); // not if a new ask just went out
  }
  note_mcb_status(now, s.seq);
  // It repeats every kMibStatusPeriod: log only what changed. The seat is deliberately
  // not in here - it moves while a button is held, and would bury everything else.
  auto shown = [](const rammp::MibStatus &m) {
    return std::tie(m.system_state, m.active_profile, m.speed, m.status_text, m.error_message,
                    m.error_footer);
  };
  static std::optional<rammp::MibStatus> last;
  if (!last || shown(*last) != shown(s)) {
    logger.info("MIB: state={} '{}' profile={} speed={:.2f} m/s error='{}' / '{}'",
                rammp::to_string(s.system_state), s.status_text, rammp::to_string(s.active_profile),
                s.speed, s.error_message, s.error_footer);
    last = s;
  }
  if (mib_status_handler) {
    mib_status_handler(s);
  }
}

void on_diagnostics(const rammp::Diagnostics &d) {
  static size_t last_count = SIZE_MAX; // log the first sample, then only a changed item count
  if (d.items.size() != last_count) {
    last_count = d.items.size();
    logger.info("Diagnostics arriving: {} items", last_count);
  }
  {
    std::lock_guard<std::mutex> lock(stats_mutex);
    diag_arrival_us[diag_arrival_total++ % kDiagArrivals] = esp_timer_get_time();
  }
  if (diagnostics_handler) {
    diagnostics_handler(d);
  }
}

void on_motors(const rammp::Motors &m) {
  static size_t last_count = SIZE_MAX; // log the first sample, then only a changed motor count
  if (m.motors.size() != last_count) {
    last_count = m.motors.size();
    logger.info("Motors arriving: {} motors", last_count);
  }
  if (motors_handler) {
    motors_handler(m);
  }
}

///////////////////////////////////////////////////////////////////////////////
// Health record

// The record's RTPS lines: the link, espp/rtps's two live counters, and how many peers
// each endpoint has matched (the proxy pools' occupancy, as far as the facade shows it).
void add_rtps_health(std::vector<std::string> &lines) {
  const uint32_t n = health_record_number();
  const RtpsMcbStats mib = rtps_comms_mcb_stats();
  const int64_t mib_age_ms = mib.last_us ? (esp_timer_get_time() - mib.last_us) / 1000 : -1;
  lines.push_back(fmt::format(
      "HEALTH rtps n={} link={} ip={}.{}.{}.{} mib_rx={} mib_lost={} mib_gap_ms={} mib_age_ms={} "
      "sfr_unexpected_sn={} history_overwrite_drops={}",
      n, rtps_comms_link_state_name(rtps_comms_link_state()), IP2STR(&ip_info.ip), mib.samples,
      mib.lost, mib.max_gap_us / 1000, mib_age_ms,
      rtps::Diagnostics::StatefulReader::sfr_unexpected_sn.load(),
      rtps::Diagnostics::Writer::history_overwrite_drops.load()));

  struct Endpoint {
    const char *label;
    const char *topic;
  };
  static constexpr Endpoint kWriters[] = {
      {"stick", rammp::kJoystickXYTwist.name},
      {"drive", rammp::kDriveCommand.name},
      {"seat", rammp::kJoystickSeatCommand.name},
      {"jog", rammp::kJoystickMotorJog.name},
      {"seat_stick", rammp::kJoystickSeatXYTwist.name},
      {"swivel_stick", rammp::kJoystickSwivelXYTwist.name},
      {"counter", rammp::kHmiCounter.name},
      {"report", rammp::kSelfTestReport.name},
      {"estop", rammp::kEStop.name},
      {"health", kHealth.name},
  };
  static constexpr Endpoint kReaders[] = {
      {"mib_status", rammp::kMibStatus.name},     {"diagnostics", rammp::kMcbDiagnostics.name},
      {"motors", rammp::kMibMotors.name},         {"command", rammp::kHmiCommand.name},
      {"brightness", rammp::kHmiBrightness.name}, {"estop", rammp::kEStop.name},
  };
  std::string readers_of = fmt::format("HEALTH readers_of n={}", n);
  for (const auto &writer : kWriters) {
    readers_of += fmt::format(" {}={}", writer.label, participant->matched_readers(writer.topic));
  }
  lines.push_back(std::move(readers_of));
  std::string writers_of = fmt::format("HEALTH writers_of n={}", n);
  for (const auto &reader : kReaders) {
    writers_of += fmt::format(" {}={}", reader.label, participant->matched_writers(reader.topic));
  }
  lines.push_back(std::move(writers_of));
}

// Builds the record, prints it and publishes it, a line at a time. On rtps_pub.
void health_tick() {
  std::vector<std::string> lines = health_record();
  add_rtps_health(lines);
  for (const auto &line : lines) {
    health_print(line);
    publish(health_pub, HealthLine{line});
    std::this_thread::sleep_for(kHealthLineGap); // one writer, one sample in flight
  }
}

///////////////////////////////////////////////////////////////////////////////
// Ethernet

void eth_event_handler(void *, esp_event_base_t, int32_t event_id, void *) {
  if (event_id == ETHERNET_EVENT_CONNECTED) {
    logger.info("Ethernet link up");
    link_up = true;
  } else if (event_id == ETHERNET_EVENT_DISCONNECTED) {
    logger.warn("Ethernet link down");
    link_up = false;
    got_ip = false; // the lease does not survive the link
  }
}

void got_ip_event_handler(void *, esp_event_base_t, int32_t, void *event_data) {
  const esp_netif_ip_info_t lease = static_cast<ip_event_got_ip_t *>(event_data)->ip_info;
  {
    std::lock_guard<std::mutex> lock(lease_mutex);
    latest_lease = lease;
    lease_ip = lease.ip.addr;
    if (participant_ip == 0) {
      ip_info = lease;
      ip_address = fmt::format("{}.{}.{}.{}", IP2STR(&lease.ip));
    }
  }
  logger.info("Got IP {}.{}.{}.{} (gateway {}.{}.{}.{})", IP2STR(&lease.ip), IP2STR(&lease.gw));
  got_ip = true;
}

void lost_ip_event_handler(void *, esp_event_base_t, int32_t, void *) {
  logger.warn("Lost IP address");
  got_ip = false;
}

// Three pings to `target`, logged; true if any came back.
bool run_ping(const ip_addr_t &target, std::string_view label) {
  struct PingStats {
    std::atomic<uint32_t> received{0};
    std::atomic<bool> done{false};
  } stats;
  esp_ping_config_t config = ESP_PING_DEFAULT_CONFIG();
  config.target_addr = target;
  config.count = 3;
  esp_ping_callbacks_t callbacks = {};
  callbacks.cb_args = &stats;
  callbacks.on_ping_success = [](esp_ping_handle_t, void *args) {
    static_cast<PingStats *>(args)->received++;
  };
  callbacks.on_ping_end = [](esp_ping_handle_t, void *args) {
    static_cast<PingStats *>(args)->done = true;
  };
  esp_ping_handle_t ping = nullptr;
  if (esp_ping_new_session(&config, &callbacks, &ping) != ESP_OK) {
    return false;
  }
  esp_ping_start(ping);
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(config.count + 2);
  while (!stats.done && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(100ms);
  }
  esp_ping_stop(ping);
  esp_ping_delete_session(ping);
  logger.info("Ping {} ({}): {}/{} replies", label, ipaddr_ntoa(&target), stats.received.load(),
              config.count);
  return stats.received > 0;
}

bool check(esp_err_t err, const char *what) {
  if (err != ESP_OK) {
    logger.error("{} failed: {}", what, esp_err_to_name(err));
  }
  return err == ESP_OK;
}

// W5500 over SPI -> esp_eth -> esp_netif with a DHCP client
bool initialize_ethernet() {
  if (!check(esp_netif_init(), "esp_netif_init")) {
    return false;
  }
  if (esp_err_t err = esp_event_loop_create_default();
      err != ESP_ERR_INVALID_STATE && !check(err, "event loop")) {
    return false;
  }
  if (esp_err_t err = gpio_install_isr_service(0);
      err != ESP_ERR_INVALID_STATE && !check(err, "gpio_install_isr_service")) {
    return false; // the W5500's INT line needs it
  }

  spi_bus_config_t bus_config = {};
  bus_config.mosi_io_num = kPinMosi;
  bus_config.miso_io_num = kPinMiso;
  bus_config.sclk_io_num = kPinSck;
  bus_config.quadwp_io_num = -1;
  bus_config.quadhd_io_num = -1;
  if (!check(spi_bus_initialize(kSpiHost, &bus_config, SPI_DMA_CH_AUTO), "spi_bus_initialize")) {
    return false;
  }

  spi_device_interface_config_t dev_config = {};
  dev_config.command_bits = 16; // W5500 address phase
  dev_config.address_bits = 8;  // W5500 control phase
  dev_config.clock_speed_hz = kSpiClockMhz * 1000 * 1000;
  dev_config.spics_io_num = kPinCs;
  dev_config.queue_size = 20;
  eth_w5500_config_t w5500_config = ETH_W5500_DEFAULT_CONFIG(kSpiHost, &dev_config);
  // cppcheck-suppress knownConditionTrueFalse ; a build-time switch, both arms are real
  w5500_config.base.int_gpio_num = kRxPollPeriodMs > 0 ? -1 : kPinInt;
  w5500_config.base.poll_period_ms = kRxPollPeriodMs;

  eth_mac_config_t mac_config = ETH_MAC_DEFAULT_CONFIG();
  eth_phy_config_t phy_config = ETH_PHY_DEFAULT_CONFIG();
  phy_config.reset_gpio_num = -1; // no reset line wired
  esp_eth_mac_t *mac = esp_eth_mac_new_w5500(&w5500_config, &mac_config);
  esp_eth_phy_t *phy = esp_eth_phy_new_w5500(&phy_config);
  if (!mac || !phy) {
    logger.error("Failed to create W5500 MAC/PHY");
    return false;
  }
  esp_eth_config_t eth_config = ETH_DEFAULT_CONFIG(mac, phy);
  esp_eth_handle_t eth_handle = nullptr;
  // the first SPI read of the chip: failing here means wiring, power, CS or a held reset
  if (!check(esp_eth_driver_install(&eth_config, &eth_handle), "W5500 driver install")) {
    return false;
  }

  uint8_t mac_addr[6] = {}; // the W5500 has no MAC of its own
  esp_read_mac(mac_addr, ESP_MAC_ETH);
  esp_eth_ioctl(eth_handle, ETH_CMD_S_MAC_ADDR, mac_addr);

  esp_netif_config_t netif_config = ESP_NETIF_DEFAULT_ETH();
  esp_netif_t *eth_netif = esp_netif_new(&netif_config);
  if (!eth_netif ||
      !check(esp_netif_attach(eth_netif, esp_eth_new_netif_glue(eth_handle)), "netif attach")) {
    return false;
  }
  esp_event_handler_register(ETH_EVENT, ESP_EVENT_ANY_ID, &eth_event_handler, nullptr);
  esp_event_handler_register(IP_EVENT, IP_EVENT_ETH_GOT_IP, &got_ip_event_handler, nullptr);
  esp_event_handler_register(IP_EVENT, IP_EVENT_ETH_LOST_IP, &lost_ip_event_handler, nullptr);
  if (!check(esp_eth_start(eth_handle), "esp_eth_start")) {
    return false;
  }
  logger.info("W5500 up, waiting for link + DHCP");
  return true;
}

///////////////////////////////////////////////////////////////////////////////
// RTPS

// RTPS announces the address it started on for as long as the participant lives (espp
// builds the locators once), so after a lease that comes back different every peer keeps
// sending to an address the HMI no longer has: the HMI still sends, and hears nothing.
// The MIB's DHCP server forgets its leases when the MIB restarts, so this happens. Only a
// new participant fixes it, and the e-stop node keeps a pointer to this one, so the HMI
// restarts (as the Wi-Fi branch does, 320efdb).
//
// Not at any moment, though. While the HMI is down its stick and its e-stop are gone, and
// the MIB holds the last stick command it had with no timeout. So the restart waits until
// the chair is not being driven from here, as far as the HMI can tell:
// - no stop is in force as the HMI's e-stop node sees it (a restart takes the node's
//   state with it, an engage() from the screen included);
// - the last MibStatus said IDLE, or none has arrived this boot;
// - the HMI has no ask for more than IDLE outstanding (drive_asked_us);
// - no stick sample off centre, to the drive, the seat or the swivel, for kStickRest.
// Until then it stays up on the old address and says so every few beats. On the new
// address the HMI hears no MibStatus, so the second condition is the last one it heard:
// if that was not IDLE (the lease changed while the chair was being driven and the MIB
// never came back into view), nothing here clears it, and the HMI stays as it was
// before this function existed, deaf until its power is cycled.
constexpr int64_t kStickRestUs = 3'000'000;
void restart_on_new_lease() {
  const uint32_t bound = participant_ip;
  const uint32_t lease = lease_ip;
  if (!got_ip || bound == 0 || lease == 0 || lease == bound) {
    return;
  }
  const auto quiet = [] {
    const int64_t moved = stick_moved_us;
    return !hmi_estop.is_active() && mib_idle && drive_asked_us == 0 &&
           (moved == 0 || esp_timer_get_time() - moved > kStickRestUs);
  };
  const esp_ip4_addr_t from{.addr = bound};
  const esp_ip4_addr_t to{.addr = lease};
  if (!quiet()) {
    static uint32_t beats = 0;
    if (beats++ % 5 == 0) {
      logger.warn("IP changed from {}.{}.{}.{} to {}.{}.{}.{}: RTPS is still on the old one. "
                  "Restarting once the chair is idle and the stick has been centred for {} s",
                  IP2STR(&from), IP2STR(&to), kStickRestUs / 1'000'000);
    }
    return;
  }
  logger.warn("IP changed from {}.{}.{}.{} to {}.{}.{}.{}: restarting to bind RTPS to it",
              IP2STR(&from), IP2STR(&to));
  std::this_thread::sleep_for(500ms); // let the log out
  if (quiet()) {
    esp_restart();
  }
}

bool start_participant() {
  // the W5500's per-frame SPI bounce buffer comes from this pool, unchecked
  logger.info("DMA-capable heap: {} free", heap_caps_get_free_size(MALLOC_CAP_DMA));
  {
    // from here the lease RTPS starts on is fixed (got_ip_event_handler)
    std::lock_guard<std::mutex> lock(lease_mutex);
    participant_ip = ip_info.ip.addr;
  }
  participant = std::make_unique<Rtps>(Rtps::Config{
      .interface_address = ip_address,
      // espp 1.4.0: which of a peer's unicast locators is on our network. The
      // laptop and the Jetson announce one per interface (Ethernet, Wi-Fi, ...).
      .interface_netmask = fmt::format("{}.{}.{}.{}", IP2STR(&ip_info.netmask)),
      .on_publisher_matched = [] { peer_matched = true; },
      .on_subscriber_matched = [] { peer_matched = true; },
      .log_level = espp::Logger::Verbosity::INFO, // DEBUG traces discovery
      // Every received datagram, every reader callback and every send (the e-stop
      // heartbeat and the stick too) runs on these workers. With espp's default of
      // two, two callbacks that block stop all RTPS traffic; four leaves two free.
      .tasks = {.receive_workers = 4},
  });
  if (!participant->start()) {
    logger.error("Failed to start RTPS participant");
    participant.reset();
    // Nothing is left of it: rtps_start tries again, on the lease as it is by then.
    std::lock_guard<std::mutex> lock(lease_mutex);
    participant_ip = 0;
    if (latest_lease.ip.addr != 0) {
      ip_info = latest_lease;
      ip_address = fmt::format("{}.{}.{}.{}", IP2STR(&ip_info.ip));
    }
    return false;
  }

  // The e-stop first, so a short endpoint pool fails anything but it (estop-core adds
  // its writer and reader; best-effort, the period resend is the reliability).
  // espp copies the topic into a std::string per publish: in-place, at this length.
  static_assert(sizeof(RAMMP_ROS_TOPIC_ESTOP) <= 16,
                "EStop topic must fit std::string's SSO buffer");
  if (!hmi_estop.attach(*participant)) {
    logger.error("Could not add the e-stop writer and reader '{}' (CONFIG_RTPS_LIMIT_* in "
                 "sdkconfig.defaults)",
                 rammp::kEStop.name);
    return false;
  }

  // 10 writers + 6 readers, plus SPDP's pair: the budget set in sdkconfig.defaults
  counter_pub = make_publisher(rammp::kHmiCounter);
  joystick_pub = make_publisher(rammp::kJoystickXYTwist);
  seat_pub = make_publisher(rammp::kJoystickSeatCommand);
  drive_pub = make_publisher(rammp::kDriveCommand);
  report_pub = make_publisher(rammp::kSelfTestReport);
  motor_jog_pub = make_publisher(rammp::kJoystickMotorJog);
  const bool ok = counter_pub && joystick_pub && seat_pub && drive_pub && report_pub &&
                  motor_jog_pub && subscribe(rammp::kHmiCommand, on_command) &&
                  subscribe(rammp::kHmiBrightness, on_brightness) &&
                  subscribe(rammp::kMibStatus, on_mib_status) &&
                  subscribe(rammp::kMcbDiagnostics, on_diagnostics) &&
                  subscribe(rammp::kMibMotors, on_motors);
  if (!ok) {
    return false;
  }
  // The seat and swivel sticks are not worth the link: without them (no room in the
  // pool, logged by make_publisher) only SeatControlScreen goes quiet.
  seat_stick_pub = make_publisher(rammp::kJoystickSeatXYTwist);
  swivel_stick_pub = make_publisher(rammp::kJoystickSwivelXYTwist);
  health_pub = make_publisher(kHealth); // last: a short pool costs only this one
  endpoints_ready = true;
  logger.info("RTPS up on {}", ip_address);

  // bench heartbeat: a counter on rammp::kHmiCounter every kHeartbeatPeriod
  heartbeat_task = std::make_unique<espp::Task>(espp::Task::Config{
      .callback = [](std::mutex &m, std::condition_variable &cv) -> bool {
        static uint32_t counter = 0;
        const auto beat_start = std::chrono::steady_clock::now();
        health_watchdog_feed(); // a publish that never returns is a dead link
        restart_on_new_lease();
        if (publish(counter_pub, rammp::UInt32{++counter}) && counter % 10 == 1) {
          logger.info("Heartbeat {}", counter);
        }
        // The record every kHealthEveryBeats, linked or not: the console gets it either
        // way. It takes a few hundred ms, taken off the wait so the counter keeps its period.
        if (counter % kHealthEveryBeats == 0) {
          health_tick();
        }
        std::unique_lock<std::mutex> lock(m);
        cv.wait_until(lock, beat_start + kHeartbeatPeriod);
        return false; // keep running
      },
      // 8 KB: the record's fmt::format calls and the core dump summary run here
      .task_config = {.name = "rtps_pub", .stack_size_bytes = 8 * 1024, .priority = 5}});
  return heartbeat_task->start();
}

} // namespace

///////////////////////////////////////////////////////////////////////////////
// Public API

void rtps_comms_on_brightness(std::function<void(float)> handler) {
  brightness_handler = std::move(handler);
}
void rtps_comms_on_mib_status(std::function<void(const rammp::MibStatus &)> handler) {
  mib_status_handler = std::move(handler);
}
void rtps_comms_on_diagnostics(std::function<void(const rammp::Diagnostics &)> handler) {
  diagnostics_handler = std::move(handler);
}
void rtps_comms_on_motors(std::function<void(const rammp::Motors &)> handler) {
  motors_handler = std::move(handler);
}
void rtps_comms_on_selftest_run(std::function<void(uint8_t)> handler) {
  selftest_run_handler = std::move(handler);
}
void rtps_comms_on_selftest_pong(std::function<void(uint16_t, int)> handler) {
  selftest_pong_handler = std::move(handler);
}

// Called only from the stick's task, which is why the edge latch can be a plain static.
bool rtps_comms_publish_adc(float x, float y, float twist, rammp::Buttons buttons) {
  const bool stopped = hmi_estop.is_active();
  static bool was_stopped = false;
  if (stopped && !was_stopped) {
    // The stop just engaged: ask the MIB to stop driving now, not at the UI's next
    // tick. A MIB that knows the e-stop stops anyway; one that does not still obeys this.
    publish(drive_pub,
            rammp::DriveCommand{rammp::DriveRequest::DISABLE, last_profile.load(), false});
    drive_asked_us = 0;
  }
  was_stopped = stopped;
  if (stopped) {
    x = y = twist = 0.0f;
  }
  if (x != 0.0f || y != 0.0f || twist != 0.0f) {
    stick_moved_us = esp_timer_get_time();
  }
  return publish(joystick_pub, rammp::XYTwist{x, y, twist, buttons});
}

bool rtps_comms_publish_seat_stick(SeatStick target, float x, float y, float twist,
                                   rammp::Buttons buttons) {
  if (hmi_estop.is_active()) {
    return false;
  }
  if (target != SeatStick::NONE && (x != 0.0f || y != 0.0f || twist != 0.0f)) {
    stick_moved_us = esp_timer_get_time();
  }
  switch (target) {
  case SeatStick::SEAT:
    return publish(seat_stick_pub, rammp::XYTwist{x, y, twist, buttons});
  case SeatStick::SWIVEL:
    return publish(swivel_stick_pub, rammp::XYTwist{x, y, twist, buttons});
  case SeatStick::NONE:
    break;
  }
  return false;
}

bool rtps_comms_publish_drive(rammp::DriveRequest request, rammp::DriveProfile profile,
                              bool push_assist) {
  last_profile = profile;
  if (hmi_estop.is_active()) {
    request = rammp::DriveRequest::DISABLE;
    push_assist = false;
  }
  drive_asked_us =
      request != rammp::DriveRequest::DISABLE || push_assist ? esp_timer_get_time() : 0;
  return publish(drive_pub, rammp::DriveCommand{request, profile, push_assist});
}

bool rtps_comms_publish_seat(rammp::SeatAxis axis, float target) {
  if (hmi_estop.is_active()) {
    return false;
  }
  return publish(seat_pub, rammp::SeatCommand{axis, target});
}

bool rtps_comms_publish_motor_jog(uint8_t axis_id, int8_t direction) {
  if (hmi_estop.is_active()) {
    return false;
  }
  return publish(motor_jog_pub, rammp::MotorJog{axis_id, direction});
}

bool rtps_comms_publish_selftest_ping(uint16_t seq) {
  return publish(counter_pub, rammp::UInt32{rammp::tagged(rammp::SelfTestTag::PING, seq)});
}

bool rtps_comms_publish_selftest_report(const rammp::SelfTestReport &report) {
  return publish(report_pub, report);
}

RtpsDiagStats rtps_comms_diag_stats() {
  std::lock_guard<std::mutex> lock(stats_mutex);
  RtpsDiagStats stats;
  if (diag_arrival_total == 0) {
    return stats;
  }
  // Rate over the samples of the last kDiagRateWindowUs, so a gap does not drag it down.
  const uint32_t stored = std::min<uint32_t>(diag_arrival_total, kDiagArrivals);
  const int64_t newest = diag_arrival_us[(diag_arrival_total - 1) % kDiagArrivals];
  int64_t oldest = newest;
  uint32_t n = 1;
  for (; n < stored; n++) {
    const int64_t earlier = diag_arrival_us[(diag_arrival_total - 1 - n) % kDiagArrivals];
    if (newest - earlier > kDiagRateWindowUs) {
      break;
    }
    oldest = earlier;
  }
  stats.last_us = newest;
  if (n >= 2 && newest > oldest) {
    stats.rate_tenths_hz = static_cast<int32_t>((n - 1) * 10'000'000LL / (newest - oldest));
  }
  return stats;
}

void rtps_comms_mcb_stats_reset() {
  std::lock_guard<std::mutex> lock(stats_mutex);
  mcb_stats = RtpsMcbStats{};
}

RtpsMcbStats rtps_comms_mcb_stats() {
  std::lock_guard<std::mutex> lock(stats_mutex);
  return mcb_stats;
}

RtpsLinkState rtps_comms_link_state() {
  if (eth_failed) {
    return RtpsLinkState::ETH_FAILED;
  }
  if (!link_up) {
    return RtpsLinkState::LINK_DOWN;
  }
  if (!got_ip) {
    return RtpsLinkState::NO_IP;
  }
  const int64_t last = last_status_us.load();
  const bool fresh = last != 0 && esp_timer_get_time() - last < kMibStatusTimeoutUs;
  return fresh ? RtpsLinkState::CONNECTED : RtpsLinkState::NO_PEER;
}

const char *rtps_comms_link_state_name(RtpsLinkState state) {
  switch (state) {
  case RtpsLinkState::ETH_FAILED:
    return "ETH_FAILED";
  case RtpsLinkState::LINK_DOWN:
    return "LINK_DOWN";
  case RtpsLinkState::NO_IP:
    return "NO_IP";
  case RtpsLinkState::NO_PEER:
    return "NO_PEER";
  case RtpsLinkState::CONNECTED:
    return "CONNECTED";
  }
  return "?";
}

std::string rtps_comms_link_state_meaning(RtpsLinkState state) {
  switch (state) {
  case RtpsLinkState::ETH_FAILED:
    return "W5500 did not answer at boot";
  case RtpsLinkState::LINK_DOWN:
    return "no Ethernet link: cable unplugged?";
  case RtpsLinkState::NO_IP:
    return "link up, but no DHCP lease";
  case RtpsLinkState::NO_PEER:
    return fmt::format("MIB not answering: no MibStatus in {} ms",
                       rammp::kMibStatusTimeout.count());
  case RtpsLinkState::CONNECTED:
    return "MibStatus arriving";
  }
  return "?";
}

bool rtps_comms_start() {
  logger.info("W5500: SCK {}, MOSI {}, MISO {}, CS {}, INT {}", static_cast<int>(kPinSck),
              static_cast<int>(kPinMosi), static_cast<int>(kPinMiso), static_cast<int>(kPinCs),
              static_cast<int>(kPinInt));
  if (!initialize_ethernet()) {
    eth_failed = true;
    return false;
  }
  // DHCP can take tens of seconds (or a cable goes in later): wait in the background.
  static auto startup_task = std::make_unique<espp::Task>(espp::Task::Config{
      .callback = [](std::mutex &m, std::condition_variable &cv) -> bool {
        if (!got_ip) {
          // No link yet, so no rtps_pub: the health record still goes to the console.
          static uint32_t waits = 0;
          if (++waits % (kHealthEveryBeats * kHeartbeatPeriod / 500ms) == 0) {
            for (const auto &line : health_record()) {
              health_print(line);
            }
          }
          std::unique_lock<std::mutex> lock(m);
          cv.wait_for(lock, 500ms);
          return false; // keep waiting
        }
        static bool pinged = false;
        if (!pinged) {
          pinged = true;
          ip_addr_t gateway{};
          ipaddr_aton(fmt::format("{}.{}.{}.{}", IP2STR(&ip_info.gw)).c_str(), &gateway);
          if (!run_ping(gateway, "gateway")) {
            logger.warn("Gateway unreachable: discovery with LAN peers will likely fail");
          }
          ip_addr_t internet{};
          ipaddr_aton("8.8.8.8", &internet);
          run_ping(internet, "internet");
        }
        if (!start_participant()) {
          if (!participant) {
            // start() itself failed and nothing was left behind, so it can be tried
            // again. A participant that started and then ran short of endpoints stays
            // as it is: the e-stop node holds a pointer to it, and a short pool is the
            // same next time.
            logger.error("RTPS participant failed to start; trying again in 5 s");
            std::unique_lock<std::mutex> lock(m);
            cv.wait_for(lock, 5s);
            return false;
          }
          logger.error("RTPS participant failed to start");
        }
        return true; // done
      },
      .task_config = {.name = "rtps_start", .stack_size_bytes = 8 * 1024, .priority = 5}});
  return startup_task->start();
}
