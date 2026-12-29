#pragma once
// The motor debug rows of the actuators page, below the seat axes.

#include <cstdint>
#include <optional>

#include "lvgl.h"

#include "hmi_ui/settings_view.hpp"
#include "messages/joystick_message.hpp"

namespace hmi::ui {

/// One row per entry of the MIB's Motors message, in its order: the short name is the board's
/// state, the label the MIB's, the number its position. The motors come from that message at run
/// time, not from a table compiled in here, so a motor added to or removed from the MIB's axis
/// table appears or goes without rebuilding the HMI.
///
/// -/+ (or the stick left/right on the focused row) is hold-to-run: while one is held, the poll
/// resends MotorJog every JOG_RESEND_MS, and the MIB stops the motor when they stop coming. The
/// MIB picks the speed and refuses a jog unless it is IDLE with the e-stop clear.
class MotorRows {
public:
  static constexpr uint32_t JOG_RESEND_MS = 100; ///< the spec: at least every 100 ms

  struct Config {
    SettingsView *settings;
    std::optional<rammp::Motors> (*take_sample)();  ///< the newest Motors sample, once
    uint32_t (*held_key)();                         ///< the arrow key the stick is holding, or 0
    void (*jog)(uint8_t axis_id, int8_t direction); ///< publishes one MotorJog; 0 = stop
  };

  constexpr explicit MotorRows(const Config &config) noexcept
      : config_(config) {}

  /// @brief Initialises the position subjects and starts the poll.
  /// app_main, before lv_task starts.
  void init();
  /// @brief Adds the rows to the actuators page (SettingsView::Config::add_motor_rows).
  /// UI task.
  void add_rows();

private:
  struct Info {
    uint8_t axis_id;
    char state[8];  // the row's short name: "OFF", "ARM", "F2"...
    char label[24]; // the row's label: "Drive L"
  };

  static void poll_cb(lv_timer_t *timer);
  void poll();
  void apply(const rammp::Motors &m);

  Config config_;
  Info info_[SettingsView::MOTOR_ROWS_MAX]{};
  int count_ = 0;
  uint32_t list_version_ = 0; // +1 when the ids or labels change
  uint32_t rows_version_ = 0; // what the rows on screen were built from
  int held_axis_ = -1;        // the axis being jogged; -1 = none
  // Each motor's position in tenths of a radian; VALUE_UNKNOWN while it is offline.
  lv_subject_t position_[SettingsView::MOTOR_ROWS_MAX]{};
};

} // namespace hmi::ui
