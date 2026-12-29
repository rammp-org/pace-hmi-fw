#pragma once
// The padlock on the LockedScreen, and the ring round it.

#include <cstdint>

#include "lvgl.h"

namespace hmi::ui {

/// The ring shows where asking to drive stands: it fills while the hold lasts, a quarter of it
/// goes round while the MIB is asked, and it closes when the MIB answers. Then the spec's 01b
/// frame: the shackle rises. The widgets and nothing else: what is asked, and when, is main's.
class LockView {
public:
  struct Config {
    lv_subject_t *locked; ///< int: 1 = locked; the ring follows a hold only while it is
  };

  constexpr explicit LockView(const Config &config) noexcept
      : config_(config) {}

  /// @brief Reads the shackle's resting geometry from the export, and sets the ring's range.
  /// app_main, before lv_task starts.
  void init();
  /// @brief Makes the ring follow a hold's fill.
  /// @param progress int: 0..HOLD_MAX
  /// app_main, before lv_task starts.
  void bind_hold(lv_subject_t *progress);
  /// @brief The ring and the padlock back at rest: empty, shackle down.
  /// UI task, lvgl_mutex held.
  void rest();
  /// @brief Asked the MIB and waiting: a quarter of the ring goes round until rest() or open().
  /// UI task, lvgl_mutex held.
  void wait();
  /// @brief The MIB said yes: the ring closes and the shackle rises, its bottom edge where it was.
  /// UI task, lvgl_mutex held.
  void open();
  /// Asked the MIB, no answer yet: the ring is going round.
  [[nodiscard]] bool waiting() const noexcept { return waiting_; }

private:
  static void spin_cb(void *ring, int32_t angle);
  static void hold_observer(lv_observer_t *observer, lv_subject_t *subject);

  Config config_;
  bool waiting_ = false;
  int32_t shackle_rest_y_ = 0;
  int32_t shackle_rest_h_ = 0;
};

} // namespace hmi::ui
