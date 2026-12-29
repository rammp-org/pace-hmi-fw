#pragma once
// Characterisation oracle: the screen formatters exactly as main/ had them before they moved to
// components/hmi_format (v6.1.0-alpha). legacy_format.cpp holds verbatim copies of
// their bodies, compiled against LVGL's own lv_snprintf (lv_sprintf_builtin.c, linked by the
// Makefile), so the golden tables in goldens.hpp record what the firmware drew. Test-only code:
// nothing in the firmware links it.

#include <cstddef>
#include <cstdint>
#include <ctime>

namespace legacy {

// Stand-in for StepperSpec, main/main.cpp:2631-2644 (verbatim layout).
struct StepperSpec {
  const char *short_name; // "S1", "M1"
  const char *label;      // "Brightness"
  int32_t min_value;
  int32_t max_value;
  int32_t step;
  uint8_t decimals; // display only: 126 with 1 decimal shows "12.6"
  const char *unit; // appended to the value; nullptr = none
  // What each value reads, min_value first, for a row that picks between
  // named options rather than a number; nullptr = a number.
  const char *const *names = nullptr;
  // Refused while the chair is driving (see setting_step).
  bool locked_only = false;
};

// Stand-in for NetLink, main/rtps_comms.hpp:16-19.
enum class NetLink : uint8_t {
  ETHERNET,
  WIFI,
};

// main/main.cpp:2774
inline constexpr int32_t kValueUnknown = INT32_MIN;

// main/main.cpp:708-714
int32_t speed_display_tenths(float mps);
// main/main.cpp:718-725 (speed_label_observer: the text it hands the label)
void speed_label_text(int32_t subject_value, char *out, size_t out_size);
// main/main.cpp:2788-2818
void stepper_format(const StepperSpec &spec, int32_t raw, char *out, size_t out_size);
// main/main.cpp:2872-2882
void seat_format(const StepperSpec &spec, int32_t raw, char *out, size_t out_size);
// main/main.cpp:2891-2914 (seat_angle_refresh: its two texts, before any lv_*)
void seat_angle_texts(const StepperSpec &spec, int32_t raw, char (&text)[32], char (&footer)[40]);
// main/main.cpp:928
bool clock_plausible(const std::tm &t);
// main/main.cpp:968-972 (clock_poll_cb: the text, when the clock is valid)
void clock_text(const std::tm &t, char (&text)[8]);
// main/main.cpp:985-987
const char *link_text(NetLink link);
// Stand-ins for the shared spec's messages: the fields the two functions below read.
struct BatteryState {
  float percentage;
  float voltage;
};
enum class BoardState : uint8_t {
  DISARMED = 0,
  ARMED = 1,
  SAFE_STOPPING = 2,
  HOLDING = 3,
  FAULT = 4,
};
struct MotorSummary {
  uint8_t online;
  BoardState state;
  uint8_t fault_code;
};
// main.cpp's battery constants
inline constexpr int32_t kBatteryNoPercent = -1;
inline constexpr int32_t kBatteryUnknown = -2;
inline constexpr int32_t kBatteryLowPercent = 20;

// main.cpp, the battery message handler; false = it returned before showing anything
bool battery_text(const BatteryState &battery, int32_t &pct_out, char (&text)[12]);
bool battery_low(int32_t pct);
// main.cpp, motor_state_name
void motor_state_name(const MotorSummary &m, char *out, size_t out_size);
// main/main.cpp:3758-3760 (diag_freq_observer: the live text)
void diag_rate_text(int32_t rate, char *out, size_t out_size);

} // namespace legacy
