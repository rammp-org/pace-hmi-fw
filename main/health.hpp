#pragma once

/**
 * @file health.hpp
 * @brief What a soak needs to tell a healthy HMI from one that is running down: why the
 *        chip last reset and how often it has since power-on, a task watchdog that
 *        turns a hung task into a counted reset, and a record of heap and stack
 *        headroom to print and publish every few seconds.
 */

#include <cstdint>
#include <string>
#include <vector>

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

/// A part the HMI cannot work without did not come up: logs it, waits and restarts, in
/// case the next start goes better (a stuck I2C bus often does). The wait is 5 s, and
/// 60 s from the fourth failed start in a row, so a board that cannot start is not
/// resetting every few seconds. Only for app_main's start-up, before rtps_comms_start():
/// until then this boot has sent the MIB nothing, so a restart takes nothing away.
[[noreturn]] void health_init_failed(const char *what);

/// Start-up got through: the next failed start counts from one again.
void health_init_done();

/// Feeds the task watchdog for the calling task, and subscribes the task the first time.
/// Call it once per loop from a task that must keep running: with
/// CONFIG_ESP_TASK_WDT_PANIC a subscribed task that goes CONFIG_ESP_TASK_WDT_TIMEOUT_S
/// without calling it panics, and the board restarts. The task must never exit.
void health_watchdog_feed();

/// The health record, one "HEALTH <section> n=<record number> key=value ..." line per
/// section: sys, coredump, heap, lvgl, and as many stack lines as the tasks need. A few
/// milliseconds of work, some of it with a heap locked: call it from a low-priority task,
/// every 10 s or so, not from a control loop.
std::vector<std::string> health_record();

/// The number of the record health_record() last built, for a caller adding its own lines.
uint32_t health_record_number();

/// Prints a record line on the serial console. Lines that start with "HEALTH " are kept
/// out of the LogScreen (log_capture.cpp), which would otherwise hold nothing else.
void health_print(const std::string &line);
