// rtps_comms.hpp for the host: the link, and a simulated MIB at the other end of it. What the
// HMI sends goes to the trace, gated by the e-stop as main/rtps_comms.cpp gates it. The MIB's
// e-stop latch is estop-core's own Latch.
#include <algorithm>
#include <array>
#include <cmath>
#include <memory>
#include <mutex>
#include <sstream>
#include <thread>

#include "rtps_participant.hpp"

#include "hmi_estop.hpp"
#include "hmi_service_link.hpp"
#include "rtps_comms.hpp"

#include "board.hpp"
#include "sched.hpp"
#include "trace.hpp"

using namespace std::chrono_literals;

namespace {

// ---- the HMI's side
std::function<void(float)> on_brightness;
std::function<void(const rammp::MibStatus &)> on_status;
std::function<void(const rammp::Diagnostics &)> on_diagnostics;
std::function<void(const rammp::BatteryState &)> on_battery;
std::function<void(const rammp::Motors &)> on_motors;
std::function<void(uint8_t)> on_selftest_run;
std::function<void(uint16_t, int)> on_selftest_pong;

NetLink net_link = NetLink::ETHERNET;
int forced_link = -1; // a RtpsLinkState, or -1: up, and as good as the MIB
bool started = false;
int64_t status_us = -1;
RtpsDiagStats diag_stats;
RtpsMcbStats mcb_stats;
std::string ssid;
bool wifi_works = true;

espp::RtpsParticipant hmi_side("hmi");
espp::RtpsParticipant mib_side("mib");

// ---- the MIB
struct Mib {
  bool on = false;
  bool obeys = true;
  bool diagnostics = true;
  bool battery = true;
  int motors = 0;
  int answer_ms = 40;
  rammp::MibStatus status;
  rammp::Diagnostics diag;
  rammp::BatteryState battery_state;
  rammp::Motors motor_list;
  int64_t answer_us = sched::FOREVER;
  rammp::MibSystemState answer = rammp::MibSystemState::IDLE;
} mib;
const char mib_wake = 0;
std::unique_ptr<estop::Latch> latch;

bool stopped_by_latch() { return latch && latch->is_active(); }

void mib_send() {
  if (!on_status || forced_link >= 0) {
    return;
  }
  rammp::MibStatus s = mib.status;
  if (stopped_by_latch()) {
    s.system_state = rammp::MibSystemState::ESTOP;
    s.error_message = latch->status().cause;
  }
  mib.status.seq++;
  status_us = sched::now_us();
  if (mcb_stats.samples++ == 0) {
    mcb_stats.first_us = status_us;
  } else {
    mcb_stats.max_gap_us = std::max(mcb_stats.max_gap_us, status_us - mcb_stats.last_us);
  }
  mcb_stats.last_us = status_us;
  on_status(s);
  if (mib.diagnostics && on_diagnostics) {
    diag_stats = {.last_us = sched::now_us(), .rate_tenths_hz = 20};
    on_diagnostics(mib.diag);
  }
  if (mib.battery && on_battery) {
    on_battery(mib.battery_state);
  }
  if (mib.motors > 0 && on_motors) {
    on_motors(mib.motor_list);
  }
}

void mib_task() {
  int64_t next = sched::now_us();
  for (;;) {
    const int64_t until = std::min(next, mib.answer_us);
    if (sched::now_us() < until) {
      sched::wait_on(&mib_wake, until);
    }
    if (sched::now_us() >= mib.answer_us) {
      mib.answer_us = sched::FOREVER;
      mib.status.system_state = mib.answer;
      if (mib.on) {
        mib_send();
      }
    }
    if (sched::now_us() >= next) {
      next += 500'000;
      if (mib.on) {
        mib_send();
      }
    }
  }
}

void mib_request(rammp::MibSystemState state) {
  if (mib.obeys) {
    mib.answer = state;
    mib.answer_us = sched::now_us() + mib.answer_ms * 1000;
    sched::wake(&mib_wake, true);
  }
}

bool connected() { return started && forced_link < 0; }

bool send_drive(rammp::DriveRequest request, rammp::DriveProfile profile, bool push) {
  trace::event("DRIVE", "request {} profile {} push {} sent {}", static_cast<int>(request),
               static_cast<int>(profile), push, connected());
  if (!connected()) {
    return false;
  }
  mib.status.active_profile = profile;
  if (push) {
    mib_request(rammp::MibSystemState::PUSH_ASSIST);
  } else if (request == rammp::DriveRequest::ENABLE) {
    mib_request(rammp::MibSystemState::ENABLED);
  } else if (request == rammp::DriveRequest::DISABLE &&
             (mib.status.system_state != rammp::MibSystemState::IDLE ||
              mib.answer_us != sched::FOREVER)) {
    mib_request(rammp::MibSystemState::IDLE);
  }
  return true;
}

} // namespace

bool espp::RtpsParticipant::publish(const std::string &topic, std::span<const uint8_t> payload) {
  std::string bytes;
  for (const uint8_t b : payload) {
    bytes += fmt::format("{:02x}", b);
  }
  trace::event("ESTOP", "{} {}", name_, bytes);
  if (peer_ != nullptr) {
    for (const ReaderConfig &reader : peer_->readers_) {
      if (reader.topic == topic) {
        reader.on_sample(payload);
      }
    }
  }
  return true;
}

// ---- rtps_comms.hpp ----------------------------------------------------------------------
const char *rtps_comms_net_link_name(NetLink l) { return l == NetLink::WIFI ? "WiFi" : "Ethernet"; }
bool rtps_comms_wifi_configured() { return !ssid.empty(); }
std::string rtps_comms_wifi_ssid() { return ssid; }
std::string rtps_comms_ip() { return connected() ? "192.168.4.2" : ""; }

std::optional<std::vector<WifiNetworkFound>> rtps_comms_wifi_scan() {
  trace::line("WIFI", "scan");
  std::this_thread::sleep_for(2500ms);
  if (!wifi_works) {
    return std::nullopt;
  }
  return std::vector<WifiNetworkFound>{{"Home", -48, true},
                                       {"A network with a very long name 32", -61, true},
                                       {"Cafe", -70, false},
                                       {"", -80, true},
                                       {"Neighbour", -88, true}};
}
WifiJoin rtps_comms_wifi_join(const std::string &name, const std::string &password) {
  trace::event("WIFI", "join '{}' '{}'", name, password);
  std::this_thread::sleep_for(3s);
  if (!wifi_works) {
    return WifiJoin::FAILED;
  }
  if (name == "Neighbour") {
    return WifiJoin::NOT_FOUND;
  }
  if (name != "Cafe" && password.size() < 8) {
    return WifiJoin::WRONG_PASSWORD;
  }
  ssid = name;
  return WifiJoin::JOINED;
}
NetLink rtps_comms_net_link() { return net_link; }
std::optional<int> rtps_comms_wifi_rssi() {
  return net_link == NetLink::WIFI ? std::optional<int>(-55) : std::nullopt;
}

RtpsLinkState rtps_comms_link_state() {
  if (!started) {
    return RtpsLinkState::LINK_DOWN;
  }
  if (forced_link >= 0) {
    return static_cast<RtpsLinkState>(forced_link);
  }
  const bool fresh = status_us >= 0 && sched::now_us() - status_us <= 2'000'000;
  return fresh ? RtpsLinkState::CONNECTED : RtpsLinkState::NO_PEER;
}
const char *rtps_comms_link_state_name(RtpsLinkState state) {
  constexpr std::array NAMES{"NET_FAILED", "LINK_DOWN", "NO_IP", "NO_PEER", "CONNECTED"};
  return NAMES[static_cast<size_t>(state)];
}
std::string rtps_comms_link_state_meaning(RtpsLinkState state) {
  return fmt::format("meaning of {}", rtps_comms_link_state_name(state));
}
bool rtps_comms_up() { return started; }
bool rtps_comms_chair_driving() {
  return rtps_comms_link_state() == RtpsLinkState::CONNECTED &&
         mib.status.system_state == rammp::MibSystemState::ENABLED;
}

void rtps_comms_on_brightness(std::function<void(float)> f) { on_brightness = std::move(f); }
void rtps_comms_on_mib_status(std::function<void(const rammp::MibStatus &)> f) {
  on_status = std::move(f);
}
void rtps_comms_on_diagnostics(std::function<void(const rammp::Diagnostics &)> f) {
  on_diagnostics = std::move(f);
}
void rtps_comms_on_battery(std::function<void(const rammp::BatteryState &)> f) {
  on_battery = std::move(f);
}
void rtps_comms_on_motors(std::function<void(const rammp::Motors &)> f) {
  on_motors = std::move(f);
}
void rtps_comms_on_selftest_run(std::function<void(uint8_t)> f) { on_selftest_run = std::move(f); }
void rtps_comms_on_selftest_pong(std::function<void(uint16_t, int)> f) {
  on_selftest_pong = std::move(f);
}

bool rtps_comms_publish_adc(float x, float y, float twist, rammp::Buttons buttons) {
  const bool stopped = hmi_estop.is_active();
  static bool was_stopped = false;
  if (stopped && !was_stopped) {
    send_drive(rammp::DriveRequest::DISABLE, mib.status.active_profile, false);
  }
  was_stopped = stopped;
  trace::event("STICK", "{} {} {} {}{}", x, y, twist, static_cast<int>(buttons),
               stopped ? " stopped" : "");
  return connected();
}
bool rtps_comms_publish_seat_stick(SeatStick target, float x, float y, float twist,
                                   rammp::Buttons buttons) {
  trace::event("SEATSTICK", "{} {} {} {} {}{}", static_cast<int>(target), x, y, twist,
               static_cast<int>(buttons), hmi_estop.is_active() ? " stopped" : "");
  return connected() && !hmi_estop.is_active();
}
bool rtps_comms_publish_drive(rammp::DriveRequest request, rammp::DriveProfile profile,
                              bool push_assist) {
  if (hmi_estop.is_active()) {
    trace::event("DRIVE", "stopped: request {} push {}", static_cast<int>(request), push_assist);
    request = rammp::DriveRequest::DISABLE;
    push_assist = false;
  }
  return send_drive(request, profile, push_assist);
}
bool rtps_comms_publish_seat(rammp::SeatAxis axis, float target) {
  trace::event("SEAT", "{} {}{}", static_cast<int>(axis), target,
               hmi_estop.is_active() ? " stopped" : "");
  if (!connected() || hmi_estop.is_active()) {
    return false;
  }
  if (mib.obeys) {
    rammp::SeatState &s = mib.status.current_seat_state;
    const std::array fields{&s.front_back_tilt, &s.lateral_tilt, &s.elevation, &s.translation};
    if (static_cast<size_t>(axis) < fields.size()) {
      *fields[static_cast<size_t>(axis)] = target;
    }
  }
  return true;
}
bool rtps_comms_publish_motor_jog(uint8_t axis_id, int8_t direction) {
  trace::event("JOG", "{} {}{}", axis_id, direction, hmi_estop.is_active() ? " stopped" : "");
  return connected() && !hmi_estop.is_active();
}
bool rtps_comms_publish_selftest_ping(uint16_t seq) {
  if (!connected() || !mib.on) {
    return false;
  }
  std::thread([seq] {
    std::this_thread::sleep_for(3ms);
    on_selftest_pong(seq, seq + 1);
  }).detach();
  return true;
}
bool rtps_comms_publish_selftest_report(const rammp::SelfTestReport &r) {
  trace::event("REPORT", "{} {} {} {} {} {} {}..{} {} {} {}", r.run_id, static_cast<int>(r.kind),
               r.index, r.count, static_cast<int>(r.result), r.value, r.lo, r.hi, r.name, r.unit,
               r.detail);
  return connected();
}
RtpsDiagStats rtps_comms_diag_stats() { return diag_stats; }
void rtps_comms_mcb_stats_reset() { mcb_stats = {}; }
RtpsMcbStats rtps_comms_mcb_stats() { return mcb_stats; }

bool rtps_comms_start(NetLink wanted) {
  net_link =
      wanted == NetLink::WIFI && rtps_comms_wifi_configured() ? NetLink::WIFI : NetLink::ETHERNET;
  hmi_side.connect(&mib_side);
  mib_side.connect(&hmi_side);
  hmi_estop.attach(hmi_side);
  for (size_t i = 0; i < rammp::kDiagCount; ++i) {
    const auto n = static_cast<int32_t>(i);
    mib.diag.items.push_back({{300 + n, 150 - 40 * n, 450 + 7 * n}});
  }
  mib.battery_state.voltage = 25.1f;
  mib.battery_state.percentage = 0.63f;
  mib.status.system_state = rammp::MibSystemState::IDLE;
  started = true;
  std::thread(mib_task).detach();
  return true;
}
void hmi_service_link_start() { trace::line("SERVICE", "started"); }

// ---- the script's commands ---------------------------------------------------------------
bool net::command(const std::string &name, const std::string &rest) {
  std::istringstream in(rest);
  if (name == "mib") {
    std::string what;
    in >> what;
    if (what == "on" || what == "off") {
      mib.on = what == "on";
    } else if (what == "obey" || what == "ignore") {
      mib.obeys = what == "obey";
    } else if (what == "slow") {
      in >> mib.answer_ms;
    } else if (what == "state") {
      int state = 0;
      in >> state;
      mib.status.system_state = static_cast<rammp::MibSystemState>(state);
      mib.answer_us = sched::FOREVER;
      if (mib.on) {
        mib_send();
      }
    } else if (what == "profile") {
      int profile = 0;
      in >> profile;
      mib.status.active_profile = static_cast<rammp::DriveProfile>(profile);
    } else if (what == "speed") {
      std::string v;
      in >> v;
      mib.status.speed = std::strtof(v.c_str(), nullptr);
    } else if (what == "seat") {
      std::array<std::string, 4> v;
      in >> v[0] >> v[1] >> v[2] >> v[3];
      mib.status.current_seat_state = {
          std::strtof(v[0].c_str(), nullptr), std::strtof(v[1].c_str(), nullptr),
          std::strtof(v[2].c_str(), nullptr), std::strtof(v[3].c_str(), nullptr)};
    } else if (what == "texts") { // status|error|footer
      std::string text;
      std::getline(in >> std::ws, text);
      const size_t a = text.find('|');
      const size_t b = text.find('|', a + 1);
      mib.status.status_text = text.substr(0, a);
      mib.status.error_message = text.substr(a + 1, b - a - 1);
      mib.status.error_footer = text.substr(b + 1);
    } else if (what == "time") {
      in >> mib.status.epoch_s >> mib.status.utc_offset_min;
    } else {
      return false;
    }
  } else if (name == "latch") {
    std::string what;
    in >> what;
    if (what == "start" && !latch) {
      latch = std::make_unique<estop::Latch>(estop::Latch::Config{.log_events = false});
      latch->start();
      latch->attach(mib_side);
    } else if (what == "clear" && latch) {
      latch->start_clear_attempt();
    } else if (what == "engage" && latch) {
      latch->engage("mib button");
    }
  } else if (name == "link") {
    in >> forced_link;
  } else if (name == "wifi") {
    in >> wifi_works;
  } else if (name == "diag") {
    int on = 0;
    in >> on;
    mib.diagnostics = on != 0;
    for (auto &item : mib.diag.items) {
      for (int32_t &v : item.values) {
        in >> v;
      }
    }
  } else if (name == "battery") {
    int on = 0;
    std::string pct;
    std::string volt;
    in >> on >> pct >> volt;
    mib.battery = on != 0;
    mib.battery_state.percentage = std::strtof(pct.c_str(), nullptr);
    mib.battery_state.voltage = std::strtof(volt.c_str(), nullptr);
  } else if (name == "motors") { // how many, and a number that changes their state
    int salt = 0;
    in >> mib.motors >> salt;
    mib.motor_list.motors.clear();
    for (int i = 0; i < mib.motors; ++i) {
      mib.motor_list.motors.push_back({static_cast<uint8_t>(i + 2),
                                       static_cast<uint8_t>((i + salt) % 5 != 0),
                                       static_cast<rammp::BoardState>((i + salt) % 5),
                                       static_cast<rammp::FaultCode>((i * salt) % 11),
                                       static_cast<float>(i) * 1.25f + static_cast<float>(salt),
                                       0.5f, fmt::format("Motor {}", i)});
    }
  } else if (name == "selftest") {
    on_selftest_run(7);
  } else if (name == "brightness") {
    float percent = 0;
    in >> percent;
    on_brightness(percent);
  } else {
    return false;
  }
  return true;
}
