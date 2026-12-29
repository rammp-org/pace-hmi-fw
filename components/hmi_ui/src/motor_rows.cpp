// MotorRows: the actuators page's motor debug rows, and their hold-to-run jog.

#include "hmi_ui/motor_rows.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <span>

#include "hmi_format/motor.hpp"
#include "ui.h"

namespace {
void motor_state_name(const rammp::MotorSummary &m, std::span<char> out) {
  hmi::format::motor_state_text(m.online != 0, static_cast<hmi::format::MotorState>(m.state),
                                static_cast<uint8_t>(m.fault_code), out);
}
static_assert(static_cast<int>(hmi::format::MotorState::DISARMED) ==
                      static_cast<int>(rammp::BoardState::DISARMED) &&
                  static_cast<int>(hmi::format::MotorState::ARMED) ==
                      static_cast<int>(rammp::BoardState::ARMED) &&
                  static_cast<int>(hmi::format::MotorState::SAFE_STOPPING) ==
                      static_cast<int>(rammp::BoardState::SAFE_STOPPING) &&
                  static_cast<int>(hmi::format::MotorState::HOLDING) ==
                      static_cast<int>(rammp::BoardState::HOLDING) &&
                  static_cast<int>(hmi::format::MotorState::FAULT) ==
                      static_cast<int>(rammp::BoardState::FAULT),
              "hmi_format's MotorState must match the shared spec's BoardState");
} // namespace

void hmi::ui::MotorRows::init() {
  for (lv_subject_t &position : position_) {
    lv_subject_init_int(&position, format::VALUE_UNKNOWN);
  }
  lv_timer_create(poll_cb, JOG_RESEND_MS, this);
}

void hmi::ui::MotorRows::add_rows() {
  // No range: a motor turns as far as it is jogged. Position in tenths of a rad, with no
  // unit, like the seat rows: "0.00 rad" overflowed the value column and scrolled.
  for (int i = 0; i < count_; i++) {
    config_.settings->row_add(
        {info_[i].state, info_[i].label, INT32_MIN + 1, INT32_MAX, 1, 1, nullptr}, &position_[i]);
  }
  rows_version_ = list_version_;
}

// A Motors sample. LVGL task: data and subjects only, the rows themselves are
// rebuilt by the poll.
void hmi::ui::MotorRows::apply(const rammp::Motors &m) {
  const int count = std::min<int>(static_cast<int>(m.motors.size()), SettingsView::MOTOR_ROWS_MAX);
  bool changed = count != count_;
  for (int i = 0; i < count; i++) {
    const rammp::MotorSummary &motor = m.motors[static_cast<size_t>(i)];
    Info &info = info_[i];
    if (info.axis_id != motor.axis_id ||
        strncmp(info.label, motor.label.c_str(), sizeof(info.label) - 1) != 0) {
      changed = true;
      info.axis_id = motor.axis_id;
      lv_snprintf(info.label, sizeof(info.label), "%s", motor.label.c_str());
    }
    motor_state_name(motor, info.state);
    lv_subject_set_int(&position_[i],
                       motor.online != 0 ? static_cast<int32_t>(std::lround(motor.position * 10.0f))
                                         : format::VALUE_UNKNOWN);
  }
  count_ = count;
  if (changed) {
    list_version_++;
  }
}

void hmi::ui::MotorRows::poll_cb(lv_timer_t *timer) {
  static_cast<MotorRows *>(lv_timer_get_user_data(timer))->poll();
}

// UI task. Keeps the motor rows in step with the list, and sends the jog for the
// one held, or a single stop when the hold ends.
void hmi::ui::MotorRows::poll() {
  if (const std::optional<rammp::Motors> sample = config_.take_sample(); sample) {
    apply(*sample);
  }
  SettingsView &settings = *config_.settings;
  const bool up = lv_screen_active() == ui_SettingsScreen &&
                  lv_subject_get_int(settings.page()) == SettingsView::ACTUATORS_PAGE;
  if (up && rows_version_ != list_version_) {
    // A motor came or went: the rows follow the list.
    settings.open_page(SettingsView::ACTUATORS_PAGE);
  }
  int axis = -1;
  int direction = 0;
  for (int i = SettingsView::SEAT_ROWS; up && i < settings.row_count() && direction == 0; i++) {
    const Info &info = info_[i - SettingsView::SEAT_ROWS];
    settings.set_short_name(i, info.state);
    direction = settings.row_held(i, config_.held_key());
    if (direction != 0) {
      axis = info.axis_id;
    }
  }
  if (direction != 0) {
    config_.jog(static_cast<uint8_t>(axis), static_cast<int8_t>(direction));
  } else if (held_axis_ >= 0) {
    config_.jog(static_cast<uint8_t>(held_axis_), 0); // let go: stop now
  }
  held_axis_ = axis;
}
