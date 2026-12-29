#pragma once
// SeatControlScreen: the stick straight to the seat.

#include <cstdint>

#include "lvgl.h"

#include "hmi_ui/nav_port.hpp"
#include "hmi_ui/on_demand_screens.hpp"

namespace hmi::ui {

/// Seat and Swivel on the seat screen open it, and
/// while it is up -- menu shut, MIB idle -- the ADC task
/// sends the stick on that one's own XYTwist topic, rammp/joystick/seat/xy_twist
/// or rammp/joystick/swivel/xy_twist, the way Drive sends it on
/// rt/rammp/joystick/xy_twist (which stays centred here). The bars show what is
/// sent. "<", or the stick button, goes back to the seat screen.
///
/// Built when opened and destroyed once left, like the OnDemandScreens. One instance; UI task,
/// lvgl_mutex held.
class SeatControlView {
public:
  enum class Target : uint8_t { SEAT, SWIVEL };

  struct Config {
    const NavPort *nav;
    BindChrome bind_chrome;
    void (*bind_lost_banner)(lv_obj_t *panel); ///< why the seat was cut short
    lv_event_cb_t screen_loaded;               ///< hands the joystick over
    bool (*seat_ready)();                      ///< the MIB takes manual seat control now
    void (*refuse)();                          ///< a refused press
    // int, -100..+100: the calibrated stick
    lv_subject_t *x;
    lv_subject_t *y;
    lv_subject_t *twist;
  };

  constexpr explicit SeatControlView(const Config &config) noexcept
      : config_(config) {}

  /// @brief Makes the screen's focus group. app_main, before lv_task starts.
  void init_group() { group_ = lv_group_create(); }
  /// Opens the screen, or refuses.
  void open(Target target);
  /// The screen is up: gives it the joystick.
  void arrive(const lv_obj_t *screen);
  /// What the screen was opened for.
  [[nodiscard]] Target target() const { return target_; }
  /// True once after "<" went back to the seat screen, so that can put its cursor on whichever
  /// button opened this one.
  [[nodiscard]] bool take_returning();

private:
  void ensure();
  static void destroy_cb(void *);
  static void unloaded_cb(lv_event_t *e);
  static void back_cb(lv_event_t *e);

  Config config_;
  lv_group_t *group_ = nullptr; // its back button, added each time the screen is built
  Target target_ = Target::SEAT;
  bool returning_ = false;
};

} // namespace hmi::ui
