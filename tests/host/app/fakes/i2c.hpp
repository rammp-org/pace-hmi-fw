// The internal I2C bus with a DRV2605 on it, as on the bench (no DA7280).
#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <system_error>
#include <vector>

#include "base_component.hpp"

namespace espp {

class I2c {
public:
  struct Config {
    uint32_t timeout_ms = 10;
    uint32_t clk_speed = 1'000'000;
  };
  template <class Register = uint8_t> struct Device {
    struct Config {
      uint8_t device_address = 0;
      int timeout_ms = 0;
      uint32_t scl_speed_hz = 0;
      Logger::Verbosity log_level = Logger::Verbosity::WARN;
    };
    Config config;
  };
  const Config &config() const { return config_; }
  bool probe_device(uint8_t address);
  bool read_at_register(uint8_t address, uint8_t reg, uint8_t *data, size_t size);
  template <class Register>
  std::shared_ptr<Device<Register>> add_device(const typename Device<Register>::Config &config,
                                               std::error_code &ec) {
    ec.clear();
    return std::make_shared<Device<Register>>(Device<Register>{config});
  }

private:
  Config config_;
};

bool i2c_write(uint8_t address, const uint8_t *data, size_t size);
bool i2c_read_register(uint8_t address, uint8_t reg, uint8_t *data, size_t size);

inline auto make_i2c_addressed_probe(const std::shared_ptr<I2c::Device<uint8_t>> &) {
  return [](uint8_t address) { return I2c().probe_device(address); };
}
inline auto make_i2c_addressed_write(const std::shared_ptr<I2c::Device<uint8_t>> &) {
  return i2c_write;
}
inline auto make_i2c_addressed_read_register(const std::shared_ptr<I2c::Device<uint8_t>> &) {
  return i2c_read_register;
}

} // namespace espp
