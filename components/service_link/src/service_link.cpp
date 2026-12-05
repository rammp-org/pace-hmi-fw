#include "service_link.hpp"

#include <algorithm>
#include <cstring>
#include <thread>

#include "esp_mac.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "lwip/sockets.h"

using namespace std::chrono_literals;

namespace hmi {

namespace {

const char *reset_reason_name(esp_reset_reason_t reason) {
  switch (reason) {
  case ESP_RST_POWERON:
    return "power-on";
  case ESP_RST_EXT:
    return "external";
  case ESP_RST_SW:
    return "software";
  case ESP_RST_PANIC:
    return "panic";
  case ESP_RST_INT_WDT:
    return "interrupt watchdog";
  case ESP_RST_TASK_WDT:
    return "task watchdog";
  case ESP_RST_WDT:
    return "watchdog";
  case ESP_RST_BROWNOUT:
    return "brownout";
  default:
    return "other";
  }
}

// The OTA stream protocol's request types (espp detail/ota_stream_protocol.hpp).
constexpr uint8_t kOtaBegin = 0x01;

} // namespace

ServiceLink::ServiceLink(const Config &config)
    : BaseComponent("ServiceLink", config.log_level)
    , config_(config)
    , ota_({.reject_same_version = false, .log_level = espp::Logger::Verbosity::INFO}) {}

ServiceLink::~ServiceLink() {
  if (task_)
    task_->stop();
  close_client();
  if (listen_fd_ >= 0)
    ::close(listen_fd_);
  if (udp_fd_ >= 0)
    ::close(udp_fd_);
}

// One select() loop over the listen socket, the client and the discovery responder; a
// newcomer replaces the client (a stale session from a closed tab must not lock the tools
// out). Frames go out whole under one mutex with a send timeout; a socket that cannot take
// a frame in time is shut down, since a partial frame would corrupt the stream.
bool ServiceLink::start() {
  if (listen_fd_ >= 0)
    return false;
  listen_fd_ = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  if (listen_fd_ < 0) {
    logger_.error("TCP socket() failed: {}", errno);
    return false;
  }
  int one = 1;
  ::setsockopt(listen_fd_, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_addr.s_addr = htonl(INADDR_ANY);
  addr.sin_port = htons(config_.tcp_port);
  if (::bind(listen_fd_, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) < 0 ||
      ::listen(listen_fd_, 1) < 0) {
    logger_.error("TCP bind/listen on :{} failed: {}", config_.tcp_port, errno);
    ::close(listen_fd_);
    listen_fd_ = -1;
    return false;
  }
  if (config_.discovery_port != 0) {
    udp_fd_ = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (udp_fd_ >= 0) {
      ::setsockopt(udp_fd_, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
      sockaddr_in u{};
      u.sin_family = AF_INET;
      u.sin_addr.s_addr = htonl(INADDR_ANY);
      u.sin_port = htons(config_.discovery_port);
      if (::bind(udp_fd_, reinterpret_cast<sockaddr *>(&u), sizeof(u)) < 0) {
        logger_.error("Discovery bind on :{} failed: {}", config_.discovery_port, errno);
        ::close(udp_fd_);
        udp_fd_ = -1;
      }
    }
  }

  const auto send_fn = [this](std::span<const uint8_t> f) { send(f); };
  ota_service_ = std::make_unique<espp::OtaService>(
      ota_,
      espp::OtaService::Config{.send = send_fn, .log_level = espp::Logger::Verbosity::INFO});
  worker_ = std::make_unique<espp::DispatcherWorker>(espp::DispatcherWorker::Config{
      .send = send_fn,
      .on_overflow = [this]() { ota_service_->on_rx_overflow(); },
      .task_config = {.name = "svc_tcp_work", .stack_size_bytes = 8 * 1024},
  });
  worker_->register_module(
      ota_service_->module_id(), [this](const espp::stream_frame::Frame &f) { handle_ota(f); },
      ota_service_->module_info());
  worker_->register_module(
      kSystemModule, [this](const espp::stream_frame::Frame &f) { handle_system(f); },
      {.name = "System", .app = "", .description = "Reset and device info", .protocol = ""});
  worker_->serve_discovery(config_.product, ota_.running_app_description().version);

  task_ = std::make_unique<espp::Task>(espp::Task::Config{
      .callback = [this](std::mutex &, std::condition_variable &) -> bool {
        serve();
        return false;
      },
      // 8 KB: this task also builds the info and task-table JSON for the discovery reply.
      .task_config = {.name = "svc_tcp", .stack_size_bytes = 8 * 1024, .priority = 3},
  });
  task_->start();
  const auto app = ota_.running_app_description();
  logger_.info("Service stream on tcp :{}{} | fw {} {} in {}{}", config_.tcp_port,
               udp_fd_ >= 0 ? fmt::format(", discovery on udp :{}", config_.discovery_port) : "",
               app.project_name, app.version, ota_.running_partition_label(),
               ota_.is_pending_verify() ? " (pending verify)" : "");
  return true;
}

void ServiceLink::serve() {
  fd_set rd;
  FD_ZERO(&rd);
  FD_SET(listen_fd_, &rd);
  int maxfd = listen_fd_;
  if (udp_fd_ >= 0) {
    FD_SET(udp_fd_, &rd);
    maxfd = std::max(maxfd, udp_fd_);
  }
  const int client = client_fd_;
  if (client >= 0) {
    FD_SET(client, &rd);
    maxfd = std::max(maxfd, client);
  }
  timeval tv{.tv_sec = 0, .tv_usec = 20000};
  if (::select(maxfd + 1, &rd, nullptr, nullptr, &tv) <= 0)
    return;
  if (udp_fd_ >= 0 && FD_ISSET(udp_fd_, &rd))
    answer_discovery();
  if (FD_ISSET(listen_fd_, &rd)) {
    sockaddr_in peer{};
    socklen_t len = sizeof(peer);
    const int fd = ::accept(listen_fd_, reinterpret_cast<sockaddr *>(&peer), &len);
    if (fd >= 0) {
      close_client();
      int one = 1;
      ::setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
      ::setsockopt(fd, SOL_SOCKET, SO_KEEPALIVE, &one, sizeof(one));
      timeval snd{.tv_sec = 0, .tv_usec = 300000};
      ::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &snd, sizeof(snd));
      worker_->request_reset(); // a new byte stream
      client_fd_ = fd;
      char ip[16];
      inet_ntoa_r(peer.sin_addr, ip, sizeof(ip));
      logger_.info("Host connected over TCP from {}", ip);
    }
  }
  if (client >= 0 && client == client_fd_ && FD_ISSET(client, &rd)) {
    uint8_t buf[512];
    const int n = ::recv(client, buf, sizeof(buf), 0);
    if (n > 0) {
      worker_->push(std::span<const uint8_t>(buf, static_cast<size_t>(n)));
    } else {
      logger_.info("Host disconnected from TCP");
      close_client();
    }
  }
}

void ServiceLink::answer_discovery() {
  char buf[64];
  sockaddr_in from{};
  socklen_t len = sizeof(from);
  const int n =
      ::recvfrom(udp_fd_, buf, sizeof(buf) - 1, 0, reinterpret_cast<sockaddr *>(&from), &len);
  if (n <= 0)
    return;
  buf[n] = 0;
  if (std::strncmp(buf, "PACE?", 5) != 0)
    return;
  const bool tasks = std::strncmp(buf, "PACE?tasks", 10) == 0 && config_.tasks;
  const std::string reply = tasks ? config_.tasks() : info();
  ::sendto(udp_fd_, reply.data(), reply.size(), 0, reinterpret_cast<sockaddr *>(&from), len);
}

void ServiceLink::send(std::span<const uint8_t> f) {
  std::lock_guard<std::mutex> lock(tx_mutex_);
  const int fd = client_fd_;
  if (fd < 0)
    return;
  size_t sent = 0;
  while (sent < f.size()) {
    const int n = ::send(fd, f.data() + sent, f.size() - sent, 0);
    if (n <= 0) {
      ::shutdown(fd, SHUT_RDWR); // the select loop sees EOF and closes the client
      return;
    }
    sent += static_cast<size_t>(n);
  }
}

void ServiceLink::close_client() {
  std::lock_guard<std::mutex> lock(tx_mutex_);
  const int fd = client_fd_.exchange(-1);
  if (fd >= 0)
    ::close(fd);
}

// ---- OTA ------------------------------------------------------------------------------

// The service owns the session state machine (and restarts after a good FINISH); this only
// stands in front of BEGIN, so the application can say no before anything is erased.
void ServiceLink::handle_ota(const espp::stream_frame::Frame &f) {
  if (!f.is_reply() && f.type == kOtaBegin && config_.refuse_ota) {
    const std::string why = config_.refuse_ota();
    if (!why.empty()) {
      logger_.warn("OTA begin refused: {}", why);
      send(espp::detail::ota_stream::make_error(
          static_cast<uint32_t>(std::errc::operation_not_permitted), why,
          ota_service_->module_id()));
      return;
    }
    logger_.warn("OTA begin: writing the other app slot");
  }
  ota_service_->handle(f);
}

void ServiceLink::confirm_image_when(std::function<bool()> healthy, std::chrono::seconds delay) {
  if (!ota_.is_pending_verify())
    return;
  logger_.warn("Running a new image ({}), pending verify: confirming it after {} s of healthy "
               "running unless a host does",
               ota_.running_partition_label(), delay.count());
  std::thread([this, healthy = std::move(healthy), delay] {
    auto since = std::chrono::steady_clock::now();
    while (ota_.is_pending_verify()) { // until a host decides, or this does
      std::this_thread::sleep_for(1s);
      if (!healthy()) {
        since = std::chrono::steady_clock::now();
        continue;
      }
      if (std::chrono::steady_clock::now() - since < delay)
        continue;
      std::error_code ec;
      if (ota_.mark_app_valid(ec))
        logger_.info("New image confirmed after {} s of healthy running", delay.count());
      else
        logger_.error("Confirming the new image failed: {}", ec.message());
      return;
    }
  }).detach();
}

// ---- system module --------------------------------------------------------------------

void ServiceLink::handle_system(const espp::stream_frame::Frame &f) {
  if (f.is_reply())
    return;
  if (f.type == kSystemReset) {
    const uint8_t which = kSystemReset;
    send(espp::stream_frame::build_frame(true, kSystemModule, kSystemOk,
                                         std::span<const uint8_t>(&which, 1)));
    logger_.warn("Reset requested over the service link");
    std::thread([] {
      std::this_thread::sleep_for(300ms);
      esp_restart();
    }).detach();
  } else if (f.type == kSystemInfo) {
    const std::string json = info();
    send(espp::stream_frame::build_frame(
        true, kSystemModule, kSystemInfoReply,
        std::span<const uint8_t>(reinterpret_cast<const uint8_t *>(json.data()), json.size())));
  }
}

// The info reply and the discovery reply: the PACE RACER's fields (EthLink::info), so one
// host tool reads both.
std::string ServiceLink::info() const {
  const auto app = ota_.running_app_description();
  // Base (eFuse) MAC: what esptool read-mac prints.
  uint8_t mac[6] = {};
  esp_read_mac(mac, ESP_MAC_BASE);
  const std::string extra = config_.info_extra ? config_.info_extra() : std::string{};
  return fmt::format(
      "{{\"product\":\"{}\",\"project\":\"{}\",\"version\":\"{}\",\"built\":\"{} {}\","
      "\"idf\":\"{}\",\"partition\":\"{}\",\"pending_verify\":{},\"reset_reason\":\"{}\","
      "\"ip\":\"{}\",\"port\":{},"
      "\"mac\":\"{:02x}:{:02x}:{:02x}:{:02x}:{:02x}:{:02x}\",\"uptime_s\":{}{}{}}}",
      config_.product, app.project_name, app.version, app.date, app.time, app.idf_version,
      ota_.running_partition_label(), ota_.is_pending_verify() ? "true" : "false",
      reset_reason_name(esp_reset_reason()), config_.ip ? config_.ip() : "", config_.tcp_port,
      mac[0], mac[1], mac[2], mac[3], mac[4], mac[5], esp_timer_get_time() / 1000000,
      extra.empty() ? "" : ",", extra);
}

} // namespace hmi
