#pragma once
// The screens built when opened and destroyed once left: Settings, Skunk Works, Diagnostics.

#include "lvgl.h"

namespace hmi::ui {

/// Binds one screen's band, TopBar and menu. The same call for every screen, so none can be left
/// with a frozen readout by missing one of the three.
using BindChrome = void (*)(lv_obj_t *band, lv_obj_t *bar, lv_obj_t *key, lv_obj_t *overlay);

/// ui_init builds every screen at boot, and every widget lands in internal RAM
/// - the DMA-capable pool the W5500's SPI bounce buffer is later allocated from,
/// with no NULL check behind it. With the Settings and Skunk Works screens both
/// resident that pool bottomed out at 415 B, after the board had already
/// boot-looped on it. So these, and Diagnostics, are destroyed right after
/// ui_init, built when opened, and destroyed again once left: at most one exists
/// at a time, and none while RTPS starts.
///
/// Everything the firmware hangs on one of them - DriveBand, TopBar and menu
/// bindings, warning banner, load hooks - is redone by its ensure function each time it is
/// built. All of it is object-bound, so it goes with the screen. One instance; UI task,
/// lvgl_mutex held.
class OnDemandScreens {
public:
  struct Config {
    BindChrome bind_chrome;
    void (*settings_built)();    ///< its warning banner
    void (*diagnostics_built)(); ///< its frequency label
    // Each screen has been left: forget its rows, before it is destroyed.
    void (*settings_left)();
    void (*actions_left)();
    void (*diagnostics_left)();
    lv_event_cb_t screen_loaded; ///< hands the joystick over
  };

  constexpr explicit OnDemandScreens(const Config &config) noexcept
      : config_(config) {}

  // Each builds its screen, unless it is there already.
  void ensure_settings();
  void ensure_actions();
  void ensure_diagnostics();

private:
  static void settings_unloaded_cb(lv_event_t *e);
  static void actions_unloaded_cb(lv_event_t *e);
  static void diagnostics_unloaded_cb(lv_event_t *e);
  // Deferred with lv_async_call: the SCREEN_UNLOADED event that asks for it is
  // the screen's own, and an object is not deleted from inside its own event.
  // Skipped if the screen was shown again in between.
  static void settings_destroy_cb(void *);
  static void actions_destroy_cb(void *);
  static void diagnostics_destroy_cb(void *);

  Config config_;
};

} // namespace hmi::ui
