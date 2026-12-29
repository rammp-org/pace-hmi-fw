#pragma once
// The chair's battery in the TopBar.

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>

#include "lvgl.h"

namespace hmi::ui {

/// The battery bar and its text on every TopBar, from the MIB's /base/battery_state. The Tab5
/// has no battery of its own (PoE powered). The text is "63%", or "25.1 V" while the MIB sends
/// a voltage but no percentage yet, or "--" with no fresh message. Below 20 % both turn orange.
class BatteryView {
public:
  static constexpr size_t TEXT_SIZE = 12;
  static constexpr int64_t STALE_US = 5'000'000; ///< no message for this long: "--"
  static constexpr uint32_t POLL_MS = 1000;      ///< how often that is checked

  struct Config {
    int64_t (*now_us)(); ///< esp_timer_get_time
  };

  constexpr explicit BatteryView(const Config &config) noexcept
      : config_(config) {}

  /// @brief Initialises both subjects, at "--". Before any `bind`.
  /// app_main, before lv_task starts.
  void init();
  /// @brief Binds one TopBar instance's battery bar and text.
  /// @param bar the TopBar instance; null does nothing
  /// UI task (app_main at boot, a screen's *_ensure later); lvgl_mutex held once lv_task runs.
  void bind(lv_obj_t *bar);
  /// @brief Starts the check for a stale battery.
  /// app_main, before lv_task starts.
  void start_poll();
  /// @brief A message with a usable reading has arrived. Any task.
  void note_received();
  /// @brief Shows a reading.
  /// @param pct 0..100, or hmi::format::BATTERY_NO_PERCENT or BATTERY_UNKNOWN
  /// @param text its text
  /// Any task, with lvgl_mutex held by the caller.
  void show(int32_t pct, const char *text);

private:
  static void bar_observer_cb(lv_observer_t *observer, lv_subject_t *subject);
  static void label_observer_cb(lv_observer_t *observer, lv_subject_t *subject);
  static void poll_cb(lv_timer_t *timer); // UI task (an LVGL timer)
  void poll();

  Config config_;
  std::atomic<int64_t> rx_us_{0}; // time of the last message; 0 = never
  lv_subject_t pct_subject_{};
  lv_subject_t text_subject_{};
  std::array<char, TEXT_SIZE> text_buf_{};
  std::array<char, TEXT_SIZE> text_prev_buf_{};
};

} // namespace hmi::ui
