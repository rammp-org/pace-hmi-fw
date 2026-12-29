#pragma once

#include <cstdint>
#include <vector>

#include "i2c.hpp"
#include "logger.hpp"

namespace hmi::feedback {

/// The DA7280's datasheet 7-bit slave address (its 0x94/0x95 values are the pre-shifted
/// 8-bit write/read forms): espp::I2c shifts internally, so the raw 7-bit address is passed.
/// The self test also reports whether the boot scan found it.
inline constexpr uint8_t kDa7280Address = 0x4A;

/// @brief DA7280 haptic driver bring-up test: a read-only register probe. app_main runs it
/// at every boot, as in v6.1.0-alpha; without the chip it only logs a warning.
/// @param logger The boot log.
/// @param i2c The Tab5 internal bus.
/// @param found_addresses What the boot scan found on that bus.
void test_da7280(espp::Logger &logger, espp::I2c &i2c, const std::vector<uint8_t> &found_addresses);

/// @brief DA7280 driver functional test: exercises vibrate()/stop(), the
/// acceleration/rapid-stop/frequency-tracking toggles, and a fault-status register peek,
/// all with the Da7280 driver class (DRO mode). Also at every boot; it returns once the
/// chip does not answer.
/// @param logger The boot log.
/// @param i2c The Tab5 internal bus.
void test_da7280_functional(espp::Logger &logger, espp::I2c &i2c);

} // namespace hmi::feedback
