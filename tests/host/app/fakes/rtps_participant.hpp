// A bus between two participants in this process, for estop-core's Node (the HMI) and Latch
// (the simulated MIB). The rest of the RTPS layer is faked one level up, at rtps_comms.hpp.
#pragma once

#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <vector>

namespace espp {
class RtpsParticipant {
public:
  struct WriterConfig {
    std::string topic;
    std::string type_name;
  };
  struct ReaderConfig {
    std::string topic;
    std::string type_name;
    std::function<void(std::span<const uint8_t>)> on_sample;
  };
  explicit RtpsParticipant(const char *name)
      : name_(name) {}
  bool add_writer(const WriterConfig &) { return true; }
  bool add_reader(const ReaderConfig &reader) {
    readers_.push_back(reader);
    return true;
  }
  bool publish(const std::string &topic, std::span<const uint8_t> payload);
  void connect(RtpsParticipant *peer) { peer_ = peer; }

private:
  const char *name_;
  RtpsParticipant *peer_ = nullptr;
  std::vector<ReaderConfig> readers_;
};
} // namespace espp
