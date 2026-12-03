#pragma once

/**
 * @file health.hpp
 * @brief What a soak needs to tell a healthy HMI from one that is running down: why the
 *        chip last reset and how often it has since power-on, and a task watchdog
 *        that turns a hung task into a counted reset.
 */

#include <cstdint>

/// Reads the reset reason, counts this boot, and logs both. First thing in app_main,
/// after log_capture_start() so the line reaches the LogScreen too.
void health_boot();

/// Boots since power was applied, this one included. The count lives in RTC memory,
/// which a reset keeps and a power cycle does not.
uint32_t health_boot_count();

/// How many of those boots followed a reset of this kind (an esp_reset_reason_t).
uint32_t health_boot_count(int reset_reason);

/// The reset reason as one word: "POWERON", "PANIC", "TASK_WDT", ...
const char *health_reset_word(int reset_reason);

/// Feeds the task watchdog for the calling task, and subscribes the task the first time.
/// Call it once per loop from a task that must keep running: with
/// CONFIG_ESP_TASK_WDT_PANIC a subscribed task that goes CONFIG_ESP_TASK_WDT_TIMEOUT_S
/// without calling it panics, and the board restarts. The task must never exit.
void health_watchdog_feed();
