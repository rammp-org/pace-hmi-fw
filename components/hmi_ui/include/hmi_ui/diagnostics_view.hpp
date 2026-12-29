#pragma once
// The DiagnosticsScreen: the MCB's live readings, one row per item of the diagnostics table.

#include <cstdint>

#include "lvgl.h"

#include "hmi_ui/nav_port.hpp"
#include "messages/joystick_message.hpp"

namespace hmi::ui {

/// One row per entry in RAMMP_DIAG_TABLE (messages/joystick_message.hpp): short label, label,
/// and up to three readings, each under its unit. The MCB publishes them all on
/// rammp::kMcbDiagnostics every rammp::kDiagPeriod.
///
/// DiagnosticsFreqLabel shows how fast they are arriving ("2.0 Hz - Live"). Once nothing has
/// arrived for rammp::kDiagTimeout - or nothing ever has - every row's text and the label turn
/// red and blink: readings the MCB stopped sending must not sit there looking current.
///
/// The red comes through LV_STATE_USER_1. The labels' text colours are themed for DEFAULT and
/// FOCUSED, and a style on a higher state outranks both without touching anything the theme
/// manager re-applies on a theme change.
///
/// The rows exist only while the screen is up; the readings keep updating without it.
class DiagnosticsView {
public:
  /// The red of a stale reading (the self test's FAIL red).
  static constexpr uint32_t STALE_COLOUR = 0xFF5050;

  /// How the samples are arriving.
  struct Stats {
    int64_t last_us;        ///< esp_timer time of the latest; 0 = never
    int32_t rate_tenths_hz; ///< arrival rate, tenths of a Hz
  };

  struct Config {
    const NavPort *nav;
    Stats (*stats)();        ///< UI task
    int64_t timeout_us;      ///< no sample for this long: stale (rammp::kDiagTimeout)
    lv_subject_t *blink;     ///< int: 0/1 blink phase
    void (*screen_ensure)(); ///< builds the screen if it is not up
  };

  constexpr explicit DiagnosticsView(const Config &config) noexcept
      : config_(config) {}

  /// @brief Initialises the readings (unknown), the stale flag (1) and the rate (0).
  /// app_main, before lv_task and RTPS start.
  void init_subjects();
  /// @brief Creates the rows' group, which outlives the screen.
  /// app_main, before lv_task starts.
  void init();
  /// @brief Keeps the stale flag and the rate current: staleness has to be polled, since
  ///        nothing happens when a sample fails to arrive.
  /// UI task (every 250 ms).
  void poll();
  /// @brief Takes one sample.
  /// @param diag the message; items and readings the table does not have are ignored
  /// RTPS receive task, with lvgl_mutex held by the caller.
  void apply(const rammp::Diagnostics &diag);
  /// @brief Builds the rows and shows the screen.
  /// UI task (a click).
  void open();
  /// @brief Binds DiagnosticsFreqLabel, each time the screen is built.
  /// @param label the label
  /// UI task.
  void bind_freq(lv_obj_t *label);
  /// @brief The screen's arrival: the joystick on the first row.
  /// @param screen the screen being shown
  /// UI task.
  void arrive(const lv_obj_t *screen);
  /// @brief Deletes the rows (their observers and events go with them).
  /// UI task (the screen's unload).
  void rows_clear();

private:
  // Which reading a value observer shows.
  struct Field {
    uint8_t item;
    uint8_t field;
  };
  static void value_observer(lv_observer_t *observer, lv_subject_t *subject);
  static void row_stale_observer(lv_observer_t *observer, lv_subject_t *subject);
  static void freq_observer(lv_observer_t *observer, lv_subject_t *subject);
  static void key_cb(lv_event_t *e);
  static void mark_stale(lv_obj_t *obj, bool stale, lv_opa_t opa);
  lv_opa_t blink_opa() const;
  void focus(int index);

  Config config_;
  // Raw, [item][reading]; VALUE_UNKNOWN until the MCB sends one.
  lv_subject_t values_[rammp::kDiagCount][rammp::kDiagFields]{};
  lv_subject_t stale_{}; // 1 = nothing within rammp::kDiagTimeout, or ever
  lv_subject_t rate_{};  // arrival rate, tenths of a Hz
  Field fields_[rammp::kDiagCount][rammp::kDiagFields]{}; // what each value observer shows
  lv_obj_t *rows_[rammp::kDiagCount]{};
  int row_count_ = 0; // rows on screen; 0 while it is not up
  int cursor_ = 0;    // which row the joystick is on
  lv_group_t *group_ = nullptr;
};

} // namespace hmi::ui
