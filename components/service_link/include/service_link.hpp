#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <span>
#include <string>

#include "base_component.hpp"
#include "dispatcher_worker.hpp"
#include "ota.hpp"
#include "ota_service.hpp"
#include "stream_frame.hpp"
#include "task.hpp"

namespace hmi {

/// @brief The HMI's service link: the framed service stream the MIB and the PACE RACERs
/// serve (espp stream_frame, routed by an espp::DispatcherWorker), on the HMI's Ethernet.
///
/// - TCP (port 5555 by default), one client at a time, carrying the modules:
///     0    OTA        espp::OtaService: firmware update, mark valid, roll back
///     0x20 system     reset, info
///     0xFF discovery  what the device serves
/// - UDP (port 5556 by default): "PACE?" in, broadcast or unicast, one JSON line back to
///   the asker: who this board is and where to connect. The PACE RACERs' discovery.
///
/// Modelled on the MIB's ServiceLink (RAMMP-mib-fw components/ServiceLink) and the PACE
/// RACER's EthLink (pace-racer-fw atos-drive/main/eth_link.hpp), with only the TCP
/// transport and without telemetry and the console: the same tools flash all three.
class ServiceLink : public espp::BaseComponent {
public:
  static constexpr uint8_t kSystemModule = 0x20;
  static constexpr uint8_t kSystemReset = 0x01;     ///< host -> device: reboot
  static constexpr uint8_t kSystemInfo = 0x02;      ///< host -> device: JSON info
  static constexpr uint8_t kSystemOk = 0x81;        ///< device -> host: [u8 request type]
  static constexpr uint8_t kSystemInfoReply = 0x82; ///< device -> host: UTF-8 JSON

  struct Config {
    std::string product{"RAMMP HMI"}; ///< Discovery name.
    uint16_t tcp_port{5555};          ///< TCP service port.
    uint16_t discovery_port{5556};    ///< UDP "PACE?" responder; 0 disables.
    /// Asked (on the service-link worker task) when a host begins an update. A non-empty
    /// answer refuses it, and is the reason the host is shown.
    std::function<std::string()> refuse_ota{nullptr};
    /// The board's address for the info reply, "" without a lease.
    std::function<std::string()> ip{nullptr};
    /// Extra members for the info reply, as `"key":value` JSON without braces.
    std::function<std::string()> info_extra{nullptr};
    /// The reply to a "PACE?tasks" datagram: the task table as one JSON object.
    std::function<std::string()> tasks{nullptr};
    espp::Logger::Verbosity log_level{espp::Logger::Verbosity::INFO};
  };

  explicit ServiceLink(const Config &config);
  ~ServiceLink();

  ServiceLink(const ServiceLink &) = delete;
  ServiceLink &operator=(const ServiceLink &) = delete;

  /// Open the TCP service port and the discovery responder. Call once the TCP/IP stack is
  /// up; a link or lease is not needed to listen.
  bool start();

  /// A new image boots PENDING_VERIFY (rollback is on); this confirms it once `healthy`
  /// has held for `delay`, if no host has. An image that never gets there stays pending,
  /// and the bootloader boots the previous one at the next reset.
  void confirm_image_when(std::function<bool()> healthy, std::chrono::seconds delay);

private:
  void handle_ota(const espp::stream_frame::Frame &frame);
  void handle_system(const espp::stream_frame::Frame &frame);
  std::string info() const;
  void serve();
  void answer_discovery();
  void send(std::span<const uint8_t> frame);
  void close_client();

  Config config_;
  espp::Ota ota_;
  std::unique_ptr<espp::OtaService> ota_service_;
  std::unique_ptr<espp::DispatcherWorker> worker_;
  std::unique_ptr<espp::Task> task_;
  int listen_fd_{-1};
  int udp_fd_{-1};
  std::atomic<int> client_fd_{-1};
  std::mutex tx_mutex_; ///< One frame at a time on the client socket.
};

} // namespace hmi
