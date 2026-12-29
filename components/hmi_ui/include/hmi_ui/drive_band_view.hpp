#pragma once
// The Drive screen's speed readout and its three drive-profile buttons.

#include <array>
#include <cstdint>

#include "lvgl.h"

#include "messages/mib_message.hpp"

namespace hmi::ui {

/// Three plain LVGL buttons, so they are already touch-clickable; all this adds
/// is what a tap means and which one looks selected. Deliberately touch-only:
/// the joystick is busy driving on this screen, and stealing left/right for menu
/// navigation is exactly the class of bug that made pulling back exit the
/// screen. One instance.
class DriveBandView {
public:
  struct Config {
    /// Hands a profile to whoever sends the drive request. Any context.
    void (*store_profile)(rammp::DriveProfile profile);
    /// A button was tapped, its profile already stored: send the request again. UI task,
    /// lvgl_mutex held.
    void (*profile_clicked)();
  };

  constexpr explicit DriveBandView(const Config &config) noexcept
      : config_(config) {}

  /// @brief Initialises the speed to 0. app_main, before bind.
  void init_speed() { lv_subject_init_int(&speed_tenths_, 0); }
  /// @brief Binds the speed label and the three buttons, and hands every reported profile to
  ///        `store_profile`. app_main, before lv_task starts.
  void bind();
  /// @brief What the MIB reports. Any task, lvgl_mutex held.
  void set_profile(rammp::DriveProfile profile);
  /// @brief The speed in tenths, as displayed. Any task, lvgl_mutex held.
  void set_speed_tenths(int32_t tenths) { lv_subject_set_int(&speed_tenths_, tenths); }

private:
  struct Button { // one button's callback data
    const DriveBandView *view;
    rammp::DriveProfile profile;
  };

  void bind_button(lv_obj_t *button, Button *data);
  static void click_cb(lv_event_t *e);
  static void button_observer(lv_observer_t *observer, lv_subject_t *subject);
  static void store_observer(lv_observer_t *observer, lv_subject_t *subject);
  static void speed_observer(lv_observer_t *observer, lv_subject_t *subject);

  Config config_;
  lv_subject_t profile_{}; // int: rammp::DriveProfile, as the MIB reports it
  // Carried as tenths so the wire stays integer; the label formats it as N.N.
  lv_subject_t speed_tenths_{};
  std::array<Button, 3> buttons_{};
};

} // namespace hmi::ui
