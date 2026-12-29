#pragma once
// The SettingsScreen: pages of -/+ rows.

#include <algorithm>
#include <cstddef>
#include <cstdint>

#include "lvgl.h"

#include "hmi_format/stepper.hpp"
#include "hmi_ui/nav_port.hpp"
#include "messages/joystick_message.hpp"
#include "settings_spec.h"

namespace hmi::ui {

/// One screen for every setting that is a few numbers. A page is a title and some rows; each row
/// is the export's SettingRow component: short label, label, value, and - / + buttons that grey
/// out at the ends of the range. Up/down move between rows, left/right step the focused one
/// (holding the stick repeats), and touch works on the buttons.
///
/// Two kinds of page, which differ only in what a step does:
///   settings   settings_spec.h. The step sets the row's subject, clamped to the range; whatever
///              owns that subject applies and saves it.
///   actuators  RAMMP_SEAT_AXIS_TABLE, reached through the PIN (DEBUG ACTUATORS). The HMI owns
///              none of these values: a step asks the MIB, and a row's number changes only when
///              MibStatus says so. That keeps a limit or an interlock one decision made in one
///              place, instead of two boards disagreeing about where the seat is. Below the seat
///              axes, one row per motor (hmi_ui/motor_rows.hpp).
///
/// The screen and its rows exist only while it is up.
class SettingsView {
public:
  /// The page number of the actuator rows, after the settings_spec.h pages.
  static constexpr int32_t ACTUATORS_PAGE = SETTINGS_PAGE_COUNT;
  static constexpr int SEAT_ROWS = static_cast<int>(rammp::kSeatAxisCount);
  /// The most motor rows the actuators page shows; a longer Motors list is cut there.
  static constexpr int MOTOR_ROWS_MAX = 16;
  static constexpr int ROWS_MAX = std::max<int>(SEAT_ROWS + MOTOR_ROWS_MAX, SETTINGS_PARAM_COUNT);
  /// How long a joystick press shows on a step button. Comfortably shorter than the 250 ms key
  /// repeat, so holding the stick reads as one blink per step.
  static constexpr uint32_t PRESS_FLASH_MS = 120;

  struct Config {
    const NavPort *nav;
    lv_subject_t *locked;        ///< int: 1 = locked; a locked_only row refuses a step while 0
    lv_subject_t *const *values; ///< each settings row's subject, in SETTINGS_PARAM_* order
    lv_subject_t *seat_values;   ///< each seat axis' value, raw units, as the MIB reported it
    void (*screen_ensure)();     ///< builds the screen if it is not up
    void (*seat_step)(size_t row, int direction); ///< one seat step: a request
    void (*add_motor_rows)();                     ///< adds the motor rows below the seat's
    void (*refuse)();                             ///< the refusal cue
  };

  constexpr explicit SettingsView(const Config &config) noexcept
      : config_(config) {}

  /// @brief Creates what outlives the screen: the press flash's timer, the rows' group and the
  ///        page subject.
  /// app_main, before lv_task starts.
  void init();
  /// The page that is up: a SETTINGS_PAGE_* or ACTUATORS_PAGE. The warning panel depends on it.
  constexpr lv_subject_t *page() noexcept { return &page_; }
  /// @brief Fills the screen for `page` and shows it.
  /// @param page a SETTINGS_PAGE_* or ACTUATORS_PAGE
  /// UI task (a click handler).
  void open_page(int32_t page);
  /// @brief The screen's arrival: the joystick on the first row.
  /// @param screen the screen being shown
  /// UI task.
  void arrive(const lv_obj_t *screen);
  /// @brief Deletes the rows; before the screen goes, so the press flash forgets its button.
  /// UI task.
  void rows_clear();
  /// @brief Adds one row below the others.
  /// @param spec how it reads and steps
  /// @param value its subject, raw units; VALUE_UNKNOWN greys both buttons
  /// UI task.
  void row_add(const format::StepperSpec &spec, lv_subject_t *value);

  /// How many rows are up; 0 while the screen is not.
  [[nodiscard]] int row_count() const noexcept { return row_count_; }
  /// @brief Which way a row is being held: a finger on one of its buttons, or the stick.
  /// @param index the row
  /// @param key the arrow key the stick is holding (LV_KEY_*), or 0
  /// @return -1, +1, or 0 for neither or both
  /// UI task.
  [[nodiscard]] int row_held(int index, uint32_t key) const;
  /// @brief Changes a row's short name; nothing when it already reads that.
  /// @param index the row
  /// @param text the name
  /// UI task.
  void set_short_name(int index, const char *text);

private:
  // Everything needed to drive one row, so a key callback or an observer gets it
  // all from one user_data pointer.
  struct Row {
    format::StepperSpec spec;
    lv_subject_t *value; // the row's whole truth; VALUE_UNKNOWN until known
    int index;           // position on the page; on the actuators page, the actuator id
    lv_obj_t *row;       // the SettingRow root; what takes focus
    lv_obj_t *value_label;
    lv_obj_t *minus;
    lv_obj_t *plus;
    SettingsView *view;
  };

  static void value_observer(lv_observer_t *observer, lv_subject_t *subject);
  static void limits_observer(lv_observer_t *observer, lv_subject_t *subject);
  static void press_flash_cb(lv_timer_t *timer);
  static void key_cb(lv_event_t *e);
  static void step_click_cb(lv_event_t *e);
  static void row_click_cb(lv_event_t *e);
  void focus(int index);
  void press_flash_end();
  void press_flash(lv_obj_t *button);
  void step(const Row *row, int direction);

  Config config_;
  lv_subject_t page_{};
  Row rows_[ROWS_MAX]{};
  int row_count_ = 0; // rows on the page that is up; 0 while the screen is not
  int cursor_ = 0;    // which row the joystick is on
  lv_group_t *group_ = nullptr;
  lv_timer_t *press_flash_timer_ = nullptr;
  lv_obj_t *press_flash_button_ = nullptr;
};

} // namespace hmi::ui
