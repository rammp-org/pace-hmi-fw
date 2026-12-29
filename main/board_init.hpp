#pragma once

// The board's own bring-up: what app_main starts before there is a UI, with nothing of the
// application in it. Each step logs what it does and why it failed.

#include <cstdint>
#include <vector>

#include "logger.hpp"

// Every device that answers on the internal I2C bus.
std::vector<uint8_t> probe_internal_i2c(espp::Logger &logger);

// The IO expanders, the LCD and its draw buffers. False if the board cannot go on.
bool board_init_panel(espp::Logger &logger);

// The IMU and the SD card. A missing card is only a warning; false means no IMU.
bool board_init_imu_and_sdcard(espp::Logger &logger);

// The battery monitor, and charging on. False if the monitor does not answer.
bool board_init_battery(espp::Logger &logger);
