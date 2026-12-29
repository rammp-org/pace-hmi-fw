#pragma once
// The ErrorBanners that say why driving, or the seat, is not permitted.

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>

#include "lvgl.h"

#include "hmi_rtps_spec.hpp"
#include "hmi_ui/link_state.hpp"
#include "hmi_ui/shared_subjects.hpp"

namespace hmi::ui {

/// Which request was refused, so a banner can say which.
enum class Refused : int32_t {
  NONE = 0,
  DRIVE = 1, ///< a push barred before it was sent; the cause is read live
  SEAT = 2,
  // These three are the MIB's own doing, so they stay up for their whole window
  // rather than clearing the moment mcb_ready() comes back true - the chair being
  // fine again is exactly what makes them worth reading.
  DRIVE_NOT_GRANTED = 3, ///< asked to drive, never got ENABLED
  DRIVE_STOPPED = 4,     ///< was driving, the MIB stopped it
  EXIT = 5,              ///< asked to stop, the MIB is still driving
  DRIVE_LOST = 6,        ///< was driving, then the link went; cause read live
  /// Drive picked from the menu while the MCB could not drive. Like SEAT: no push holds it up,
  /// so it stays its window unless the cause clears.
  DRIVE_MENU = 7,
  /// Asked for push assist (the Skunk Works tile), never got PUSH_ASSIST. The MIB's own doing,
  /// like DRIVE_NOT_GRANTED.
  PUSH_ASSIST = 8,
};

/// One cause, several banners. On the Locked screen, and on the screens a menu refusal can happen
/// over: why a request to drive, or to open Seat Functions, was refused. On the Drive and Seat
/// screens: why it was cut short, by the link dropping or the MCB faulting. All word the cause
/// from hmi_rtps_spec.hpp.
///
/// The refusal subject records only THAT a request was refused. The banners work out WHY from the
/// cause subjects whenever any of them changes, so they always name the current cause - cable
/// back in but no DHCP lease yet, say - rather than the one at the moment it first went wrong.
class RefusalView {
public:
  static constexpr uint32_t SHOW_MS = 3000;      ///< how long one refusal stays up
  static constexpr uint32_t EXIT_SHOW_MS = 2000; ///< a refused exit gets its own dwell

  struct Config {
    const SharedSubjects *shared;
    lv_subject_t *estop;           ///< int: EStopCause
    lv_subject_t *estop_fresh;     ///< int: 1 while the MIB's own EStop messages arrive
    const char *estop_remote_text; ///< the MIB's "source: reason"
    bool (*wifi)();                ///< the link is WiFi
    bool (*mcb_ready)();           ///< driving could be asked for right now
    std::optional<rammp::MibSystemState> (*mib_mode)(); ///< the MIB mode with its own banner
    bool (*start_is_stick)(); ///< "Start driving" is the stick, not its button
    bool (*start_held)();     ///< whichever it is, held right now
    bool (*menu_open)();
    void (*play_warning)(); ///< a banner has come up on the screen in front
    void (*refuse)();       ///< the refusal cue, for a refused push
    int64_t (*now_us)();
  };

  constexpr explicit RefusalView(const Config &config) noexcept
      : config_(config) {}

  /// @brief Initialises the MIB's error texts, empty. app_main, before any banner binds.
  void init_texts();
  /// @brief Initialises the refusal subject and its timer. app_main, before any banner binds.
  void init();
  /// @brief Takes the MIB's words for what is wrong.
  /// @param text the reason; empty when the MIB gave none
  /// @param footer the line below it; may be empty
  /// Any task, lvgl_mutex held.
  void set_error(const char *text, const char *footer);
  /// @brief Binds a banner that says which request was refused: the Locked screen, and the
  ///        screens a menu refusal lands on. Null does nothing.
  /// app_main, or a screen's *_ensure (UI task).
  void bind_refused_panel(lv_obj_t *panel);
  /// @brief Binds a banner that says what cut the drive or the seat short. Null does nothing.
  /// app_main, or a screen's *_ensure (UI task).
  void bind_lost_panel(lv_obj_t *panel);
  /// @brief Binds `cb` on `target` to every subject the cause depends on, so the subject
  ///        argument each observer gets is ignored: whichever fired, the answer depends on all
  ///        of them. Also keeps `target` out of the overdraw pass.
  /// app_main, or a screen's *_ensure (UI task).
  void bind_to_cause(lv_obj_t *target, lv_observer_cb_t cb, void *user_data = nullptr);
  /// @brief Fills a banner with what is wrong now, in the "it was working" words.
  /// UI task, lvgl_mutex held.
  void fill_lost(lv_obj_t *panel);
  /// @brief Shows or hides a banner, sounding the warning when one comes up on the screen in
  ///        front. Only on the rise, because every cause subject re-runs the observers.
  /// UI task, lvgl_mutex held.
  void show(lv_obj_t *panel, bool up) const;
  /// @brief Raises a refusal, restarting the countdown of one already up.
  /// @param which what was refused
  /// @param show_ms how long it stays
  /// UI task, lvgl_mutex held.
  void raise_banner(Refused which, uint32_t show_ms = SHOW_MS);
  /// @brief Runs with the hold gestures, on the same input and cadence as the unlock hold it
  ///        shadows: refuses a push while the MCB is not ready, and clears one whose cause went.
  /// UI task, lvgl_mutex held.
  void poll();

private:
  struct Lines {
    const char *body;
    const char *footer;
  };

  [[nodiscard]] Lines link_text(LinkState link) const;
  [[nodiscard]] Refused refused();
  void fill_drive_blocked(lv_obj_t *panel, const char *link_title, const char *mcb_title);
  void fill_mib_reason(lv_obj_t *panel, const char *title, const char *fallback_body,
                       const char *fallback_footer);
  bool fill_mib_mode(lv_obj_t *panel);
  void clear();
  static void refused_observer(lv_observer_t *observer, lv_subject_t *subject);
  static void lost_observer(lv_observer_t *observer, lv_subject_t *subject);
  static void timer_cb(lv_timer_t *timer);

  Config config_;
  lv_subject_t refused_{}; // int: Refused; a banner is up unless NONE
  // Created paused and re-armed by each refusal, so a second push restarts the
  // countdown rather than stacking a timer.
  lv_timer_t *timer_ = nullptr;
  int64_t pressed_at_us_ = 0;       // when the push being timed began; 0 = none
  bool refused_this_press_ = false; // once per press
  lv_subject_t error_text_{};
  lv_subject_t error_footer_{};
  std::array<char, rammp::kErrorTextLen> error_text_buf_{};
  std::array<char, rammp::kErrorTextLen> error_text_prev_buf_{};
  std::array<char, rammp::kErrorFooterLen> error_footer_buf_{};
  std::array<char, rammp::kErrorFooterLen> error_footer_prev_buf_{};
};

} // namespace hmi::ui
