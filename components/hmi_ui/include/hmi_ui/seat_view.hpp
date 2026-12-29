#pragma once
// The SeatScreen: the function buttons, and the adjustment page over them (spec 04b).

#include <array>
#include <cstddef>
#include <cstdint>

#include "lvgl.h"

#include "hmi_format/stepper.hpp"
#include "hmi_ui/button_grid.hpp"
#include "hmi_ui/fn.hpp"
#include "hmi_ui/nav_port.hpp"
#include "messages/joystick_message.hpp"

namespace hmi::ui {

/// The seat screen's two pages. The joystick walks each page as the grid the user sees rather
/// than as the flat list LVGL's own focus_next would give, and each has its own group and cursor:
///
///     function buttons                adjustment page (spec 04b)
///     [ FB Tilt   ] [ Side Tilt   ]   [ < ]
///     [ Elevation ] [ Translation ]   [     -     ] [     +     ]
///     [ Seat      ] [ Swivel      ]   [ 0deg ] [ 15deg ] [ 25deg ]
///
/// Picking one of the four function buttons names its motion on the adjustment page and shows
/// it over the buttons; "<", or left from the first column, hides it again. The page's buttons
/// step the motion or send it to a preset. Seat and Swivel hand the stick to the seat.
///
/// This view only asks: `step` and `request` send, and the numbers show what the MIB reports.
class SeatView {
public:
  static constexpr size_t AXES = rammp::kSeatAxisCount;

  struct Config {
    const NavPort *nav;
    lv_subject_t *values;                    ///< main's seat_axis_value[AXES]; int, raw units
    void (*step)(size_t row, int direction); ///< one step from the MIB's value
    void (*request)(rammp::SeatAxis axis, int32_t target); ///< an absolute target, raw units
    void (*stick_to_seat)();                               ///< opens SeatControlScreen, seat
    void (*stick_to_swivel)();                             ///< opens SeatControlScreen, swivel
  };

  constexpr explicit SeatView(const Config &config) noexcept
      : config_(config)
      , buttons_grid_{.off_bottom = config.nav->to_key}
      , adjust_grid_{.left_edge_is_back = true,
                     .off_bottom = config.nav->to_key,
                     .off_left = bind<&SeatView::show_buttons_page>(this)} {}
  SeatView(const SeatView &) = delete; // the grids point at it
  SeatView &operator=(const SeatView &) = delete;

  /// @brief Wires both pages: their grids, groups, focus looks and click callbacks.
  /// app_main, before lv_task starts.
  void init_pages();
  /// @brief Initialises the value subjects (unknown until the MIB reports) and binds the
  ///        numbers and the motion's name on both pages.
  /// app_main, before lv_task starts; before anything else binds to the values.
  void init_values();
  /// @brief Hides the adjustment page and hands the joystick back to the function buttons,
  ///        on the one last selected.
  /// UI task.
  void show_buttons_page();
  /// @brief The screen's arrival: the function buttons, with the cursor on one of them.
  /// @param row the button's row
  /// @param col its column
  /// UI task.
  void arrive(int row, int col);

private:
  void fill_grids();
  static constexpr int button_axis(int row, int col);
  static int32_t preset_target(size_t row, const lv_obj_t *label);
  void angle_refresh();
  // LVGL event callbacks; user_data is the view. UI task.
  static void click_cb(lv_event_t *e);
  static void adjust_click_cb(lv_event_t *e);
  static void back_cb(lv_event_t *e);
  // Value observers. UI task, or the RTPS receive task under lvgl_mutex.
  static void angle_observer(lv_observer_t *observer, lv_subject_t *subject);
  static void button_value_observer(lv_observer_t *observer, lv_subject_t *subject);

  static constexpr size_t FUNCTION_TEXT_SIZE = 24;
  static_assert(FUNCTION_TEXT_SIZE > sizeof("Elevation"), "label buffer too small");

  Config config_;
  ButtonGrid buttons_grid_;
  ButtonGrid adjust_grid_;
  lv_group_t *buttons_group_ = nullptr;
  lv_group_t *adjust_group_ = nullptr;
  // The label each function button names on the adjustment page; null for Seat and Swivel.
  lv_obj_t *labels_[GRID_MAX_ROWS][GRID_MAX_COLS]{};
  int selected_axis_ = -1; // the axis the adjustment page shows; -1 until a button picks one
  // How each axis' number is drawn. The observers hold pointers into it.
  std::array<format::StepperSpec, AXES> formats_{};
  // Which seat function the adjustment page is showing. A subject, so the label is reached
  // the same way as every other piece of UI state (see CLAUDE.md).
  lv_subject_t function_subject_{};
  std::array<char, FUNCTION_TEXT_SIZE> function_buf_{};
  std::array<char, FUNCTION_TEXT_SIZE> function_prev_buf_{};
};

} // namespace hmi::ui
