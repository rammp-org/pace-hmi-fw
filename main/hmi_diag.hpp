#pragma once

/**
 * @file hmi_diag.hpp
 * @brief Timing counters for the stick stream, read over the service link's discovery port
 *        (udp :5556), to find what holds the HMI's samples back when a ROS 2 participant
 *        leaves the network.
 *
 * Every counter is cumulative since boot, so a host that polls can difference two reads
 * and no read disturbs another. "PACE?" returns them in the info reply's `diag` object;
 * "PACE?tasks" returns every task's priority, unused stack and run time.
 */

#include <cstdint>
#include <string>

/// The top of one stick task cycle. Any one task.
void hmi_diag_stick_cycle();
/// How long the three ADC reads of one cycle took.
void hmi_diag_adc_read(int64_t duration_us);
/// How long one stick publish call took, and whether the sample was taken.
void hmi_diag_stick_publish(int64_t duration_us, bool sent);

/// `"diag":{...}`, for the service link's info reply. Any task.
std::string hmi_diag_json();
/// The task table as JSON; at most 1 s old. Any task.
std::string hmi_diag_tasks_json();
