// The drive logic of v6.1.0-alpha, copied verbatim from main/main.cpp between the two marks, with
// stand-ins for what it calls. The tests run it beside hmi::drive. Do not tidy the copy: that it
// is the release's own code is the point.

#include "legacy_drive.hpp"

#include <atomic>
#include <chrono>
#include <optional>
#include <utility>

#include "hmi_rtps_spec.hpp"

namespace {

// --- LVGL, the network and the screens, as much of them as the code below touches ---------------

struct lv_subject_t {
  int32_t value;
};
struct lv_obj_t {
  drive_test::Screen screen;
};
struct lv_timer_t {
  void (*callback)(lv_timer_t *);
};
struct lv_event_t {
  lv_obj_t *overlay;
};
enum class RtpsLinkState : int32_t { CONNECTED = drive_test::LINK_CONNECTED };
enum class SeatStick : uint8_t { NONE, SEAT, SWIVEL };
enum { LV_SCREEN_LOAD_ANIM_NONE, LV_SCREEN_LOAD_ANIM_FADE_ON };
enum {
  kRefusedDrive = 1,
  kRefusedSeat = 2,
  kRefusedDriveNotGranted = 3,
  kRefusedDriveStopped = 4,
  kRefusedExit = 5,
  kRefusedDriveLost = 6,
  kRefusedPushAssist = 8,
};
constexpr int32_t kEStopNone = 0;
constexpr uint32_t kDriveRefusedShowMs = 3000;
constexpr uint32_t kExitRefusedShowMs = 2000;
constexpr uint32_t kHomeFadeMs = 280;
constexpr int32_t kHoldMax = 1000;
constexpr int32_t kShackleRisePx = 10;
constexpr int32_t shackle_rest_y = 0;
constexpr int32_t shackle_rest_h = 0;

drive_test::Seen seen;
int64_t now_us;

lv_subject_t locked_subject{1};
lv_subject_t mib_state_subject{0};
lv_subject_t rtps_link_subject{0};
lv_subject_t estop_subject{0};
int32_t lv_subject_get_int(const lv_subject_t *subject) { return subject->value; }
void lv_subject_set_int(lv_subject_t *subject, int32_t value) { subject->value = value; }

lv_obj_t locked_screen{drive_test::Screen::LOCKED};
lv_obj_t drive_screen{drive_test::Screen::DRIVE};
lv_obj_t seat_screen{drive_test::Screen::SEAT};
lv_obj_t seat_control_screen{drive_test::Screen::SEAT_CONTROL};
lv_obj_t other_screen{drive_test::Screen::OTHER};
lv_obj_t *ui_LockedScreen = &locked_screen;
lv_obj_t *ui_DriveScreen = &drive_screen;
lv_obj_t *ui_SeatScreen = &seat_screen;
lv_obj_t *ui_SeatControlScreen = nullptr; // built the first time it is opened
lv_obj_t *active_screen = &locked_screen;
lv_obj_t *fading_in = nullptr;
lv_obj_t *lv_screen_active() { return active_screen; }
void ui_LockedScreen_screen_init() {}
void ui_DriveScreen_screen_init() {}

struct NavChrome {
  lv_obj_t *overlay;
};
lv_obj_t menu_overlay{drive_test::Screen::OTHER};
NavChrome chrome{&menu_overlay};
NavChrome *nav_chrome_of(const lv_obj_t *screen) { return screen != nullptr ? &chrome : nullptr; }
lv_obj_t *nav_menu_open = nullptr;
void *lv_event_get_user_data(lv_event_t *event) { return std::exchange(event->overlay, nullptr); }

std::atomic<bool> stick_drives{false};
std::atomic<bool> stick_wait_centre{false};
std::atomic<SeatStick> stick_seat{SeatStick::NONE};
SeatStick seat_control_target = SeatStick::SEAT;
std::atomic<int> drive_profile_published{0};

int64_t esp_timer_get_time() { return now_us; }
void rtps_comms_publish_drive(rammp::DriveRequest request, int, bool push_assist) {
  seen.events.push_back({'P', static_cast<int>(request), push_assist ? 1 : 0});
}
void entry_refused_show(int32_t which, uint32_t show_ms) {
  seen.events.push_back({'B', which, static_cast<int>(show_ms)});
}
void refusal_feedback() { seen.events.push_back({'F', 0, 0}); }
namespace espp::Drv2605 {
enum class Waveform { STRONG_CLICK };
}
void haptic_play(espp::Drv2605::Waveform, int slots) { seen.events.push_back({'C', slots, 0}); }

lv_obj_t ring;
lv_obj_t *ui_LockRing = &ring;
lv_obj_t *ui_Shackle = &ring;
void ring_spin_cb() {}
void lv_anim_delete(lv_obj_t *, void (*)()) {}
void lv_arc_set_rotation(lv_obj_t *, int) {}
void lv_arc_set_value(lv_obj_t *, int32_t value) { seen.ring_open = value == kHoldMax; }
void lv_obj_set_y(lv_obj_t *, int32_t) {}
void lv_obj_set_height(lv_obj_t *, int32_t) {}

lv_timer_t the_timer;
lv_timer_t *lv_timer_create(void (*callback)(lv_timer_t *), uint32_t, void *) {
  the_timer.callback = callback;
  seen.timer = true;
  return &the_timer;
}
void lv_timer_set_repeat_count(lv_timer_t *, int) {}
void lv_timer_delete(lv_timer_t *) { seen.timer = false; }

void nav_update_stick_gate();
void nav_open_menu(lv_obj_t *overlay);
void nav_close_menu();
void nav_home();
void _ui_screen_change(lv_obj_t **target, int animation, uint32_t, int, void (*)());

// --- v6.1.0-alpha, verbatim ---------------------------------------------------------------------

static constexpr uint32_t kUnlockAdvanceMs = 1000;
static constexpr uint32_t kUnlockDissolveMs = 280;
static lv_timer_t *unlock_advance_timer = nullptr;
static bool lock_waiting = false;
static void lock_visual_wait() { lock_waiting = true; } // its animation is left out
static constexpr int64_t kDriveAnswerUs =
    std::chrono::duration_cast<std::chrono::microseconds>(rammp::kMibStatusPeriod +
                                                          std::chrono::milliseconds{250})
        .count();
static constexpr int64_t kDriveWaitUs =
    std::chrono::duration_cast<std::chrono::microseconds>(rammp::kMibStatusTimeout).count();
static std::atomic<rammp::DriveRequest> drive_request{rammp::DriveRequest::DISABLE};
static int64_t drive_wait_until_us; // 0 = not waiting for an answer
static int64_t drive_wait_warn_us;  // 0 = nothing left to say about that request
static int64_t drive_exit_until_us; // 0 = not waiting for the MIB to stop
static bool drive_exit_requested;
static bool drive_exit_then_menu;
static int64_t push_assist_wait_until_us; // 0 = not waiting for an answer
static constexpr int64_t kPushAssistExitResendUs = 500 * 1000;
static std::atomic<int64_t> push_assist_exit_sent_us{0};
static std::atomic<int64_t> push_assist_exit_since_us{0}; // 0 = nothing unanswered
static bool push_assist_exit_then_menu = false;
static std::atomic<bool> push_assist_refused_input{false};
static bool nav_menu_on_arrival = false;

static bool mcb_ready();
static bool seat_ready();

static void lock_visual_rest() {
  lock_waiting = false;
  lv_anim_delete(ui_LockRing, ring_spin_cb);
  lv_arc_set_rotation(ui_LockRing, 270);
  lv_arc_set_value(ui_LockRing, 0);
  lv_obj_set_y(ui_Shackle, shackle_rest_y);
  lv_obj_set_height(ui_Shackle, shackle_rest_h);
}

void nav_update_stick_gate() {
  stick_drives.store(lv_subject_get_int(&locked_subject) == 0 &&
                     lv_screen_active() == ui_DriveScreen && nav_menu_open == nullptr);
  // The seat stick the same way, and only while the MIB would take manual seat
  // control (seat_ready: IDLE). Re-checked on every rtps_poll tick, so a MIB that
  // starts driving or faults cuts the seat stick within one tick.
  const bool seat = ui_SeatControlScreen != nullptr && lv_screen_active() == ui_SeatControlScreen &&
                    nav_menu_open == nullptr && seat_ready();
  stick_seat.store(seat ? seat_control_target : SeatStick::NONE);
}

static bool mcb_ready() {
  const auto state = static_cast<rammp::MibSystemState>(lv_subject_get_int(&mib_state_subject));
  return lv_subject_get_int(&estop_subject) == kEStopNone &&
         static_cast<RtpsLinkState>(lv_subject_get_int(&rtps_link_subject)) ==
             RtpsLinkState::CONNECTED &&
         (state == rammp::MibSystemState::IDLE || state == rammp::MibSystemState::ENABLED ||
          state == rammp::MibSystemState::SHARED);
}

static bool seat_ready() {
  return lv_subject_get_int(&estop_subject) == kEStopNone &&
         static_cast<RtpsLinkState>(lv_subject_get_int(&rtps_link_subject)) ==
             RtpsLinkState::CONNECTED &&
         static_cast<rammp::MibSystemState>(lv_subject_get_int(&mib_state_subject)) ==
             rammp::MibSystemState::IDLE;
}

static std::optional<rammp::MibSystemState> mib_mode() {
  const auto state = static_cast<rammp::MibSystemState>(lv_subject_get_int(&mib_state_subject));
  const bool connected = static_cast<RtpsLinkState>(lv_subject_get_int(&rtps_link_subject)) ==
                         RtpsLinkState::CONNECTED;
  if (connected &&
      (state == rammp::MibSystemState::AUTONOMOUS || state == rammp::MibSystemState::ESTOP ||
       state == rammp::MibSystemState::PUSH_ASSIST)) {
    return state;
  }
  return std::nullopt;
}

static void unlock_advance_cb(lv_timer_t *) {
  unlock_advance_timer = nullptr; // repeat_count 1: LVGL deletes it after this
  _ui_screen_change(&ui_DriveScreen, LV_SCREEN_LOAD_ANIM_FADE_ON, kUnlockDissolveMs, 0,
                    &ui_DriveScreen_screen_init);
}

static void set_locked(bool locked) {
  if (unlock_advance_timer) {
    lv_timer_delete(unlock_advance_timer);
    unlock_advance_timer = nullptr;
  }
  if (locked) {
    lock_visual_rest();
    _ui_screen_change(&ui_LockedScreen, LV_SCREEN_LOAD_ANIM_NONE, 0, 0,
                      &ui_LockedScreen_screen_init);
  } else {
    unlock_advance_timer = lv_timer_create(unlock_advance_cb, kUnlockAdvanceMs, nullptr);
    lv_timer_set_repeat_count(unlock_advance_timer, 1);
  }
  lv_subject_set_int(&locked_subject, locked ? 1 : 0);
  nav_update_stick_gate();
}

static bool unlock_applies() {
  return lv_subject_get_int(&locked_subject) != 0 && !lock_waiting &&
         lv_screen_active() == ui_LockedScreen && nav_menu_open == nullptr && mcb_ready();
}

static void drive_publish() {
  rtps_comms_publish_drive(drive_request.load(), drive_profile_published.load(), false);
}

static void drive_ask(rammp::DriveRequest request) {
  drive_request.store(request);
  drive_publish();
}

static void push_assist_ask() {
  rtps_comms_publish_drive(rammp::DriveRequest::DISABLE, drive_profile_published.load(), true);
  push_assist_wait_until_us = esp_timer_get_time() + kDriveAnswerUs;
}

static void push_assist_exit() {
  const int64_t now = esp_timer_get_time();
  if (now - push_assist_exit_sent_us.load() < kPushAssistExitResendUs) {
    return;
  }
  push_assist_exit_sent_us.store(now);
  int64_t none = 0;
  push_assist_exit_since_us.compare_exchange_strong(none, now);
  rtps_comms_publish_drive(rammp::DriveRequest::DISABLE, drive_profile_published.load(), false);
}

static void push_assist_exit_then_open_menu() {
  push_assist_exit_then_menu = true;
  push_assist_exit_sent_us.store(0); // a key press is always sent
  push_assist_exit();
}

static void lock_open() {
  lock_waiting = false;
  lv_anim_delete(ui_LockRing, ring_spin_cb);
  lv_arc_set_rotation(ui_LockRing, 270);
  lv_arc_set_value(ui_LockRing, kHoldMax);
  lv_obj_set_y(ui_Shackle, shackle_rest_y - kShackleRisePx);
  lv_obj_set_height(ui_Shackle, shackle_rest_h + kShackleRisePx);
  haptic_play(espp::Drv2605::Waveform::STRONG_CLICK, 1);
  set_locked(false);
}

static void drive_screen_follow_state() {
  const bool connected = static_cast<RtpsLinkState>(lv_subject_get_int(&rtps_link_subject)) ==
                         RtpsLinkState::CONNECTED;
  const auto state = static_cast<rammp::MibSystemState>(lv_subject_get_int(&mib_state_subject));
  const bool driving = connected && (state == rammp::MibSystemState::ENABLED ||
                                     state == rammp::MibSystemState::SHARED);
  const bool locked = lv_subject_get_int(&locked_subject) != 0;

  // Push assist is a screen of its own, the Locked one with the mode's banner, and it
  // is left only through the MIB: whatever else was up goes, the menu with it.
  if (connected && locked && state == rammp::MibSystemState::PUSH_ASSIST &&
      (lv_screen_active() != ui_LockedScreen || nav_menu_open != nullptr)) {
    nav_home();
    return;
  }
  if (driving && locked) {
    // The chair drives: the HMI has to say so, asked or not. The screen stays
    // where it is -- spec V2 keeps drive ACTIVE across the menu and the other
    // screens, and the stick only drives from Drive (stick_drives) -- but
    // coming from Locked, the unlock plays and Drive follows.
    drive_wait_until_us = 0; // whatever was being waited for, it happened
    drive_wait_warn_us = 0;  // and there is nothing to complain about
    drive_exit_until_us = 0; // any older request to stop is stale
    drive_exit_requested = false;
    drive_exit_then_menu = false;
    lock_open();
    return;
  }
  if (!driving && !locked) {
    // Stopped. Asked for, or done to us? Leaving on request needs no
    // explanation; the MIB stopping the chair by itself does, and it has to be
    // said on the screen the user lands on.
    const bool asked = drive_exit_requested;
    const bool then_menu = asked && drive_exit_then_menu;
    drive_exit_until_us = 0;
    drive_exit_requested = false;
    drive_exit_then_menu = false;
    // Before set_locked: an instant screen change loads the Locked screen, and
    // runs nav_arrive, inside it.
    nav_menu_on_arrival = then_menu;
    set_locked(true);
    if (!asked && !mib_mode()) {
      // The link going is not the MIB deciding anything: say which it was.
      // kRefusedDriveLost reads the cause live ("RTPS LINK") and clears when
      // the MCB is back; kRefusedDriveStopped is the MIB's own decision. A MIB
      // mode needs neither: its own banner says why.
      entry_refused_show(connected ? kRefusedDriveStopped : kRefusedDriveLost, kDriveRefusedShowMs);
    }
    return;
  }
  // The seat screen needs the MCB as much as driving does. Losing it there is
  // a way out, not a screen left looking live: home, with the reason.
  const lv_obj_t *const screen = lv_screen_active();
  if ((screen == ui_SeatScreen ||
       (ui_SeatControlScreen != nullptr && screen == ui_SeatControlScreen)) &&
      !mcb_ready()) {
    nav_home();
    entry_refused_show(kRefusedSeat, kDriveRefusedShowMs);
    return;
  }
  // Asked, and the answer window has passed without ENABLED: the refusal is on
  // the banner (drive_wait_poll), so the ring stops going round.
  if (locked && lock_waiting && drive_wait_warn_us == 0) {
    lock_visual_rest();
  }
}

static void drive_wait_poll() {
  drive_screen_follow_state();
  // The seat stick also hangs on the MIB's state, which no navigation
  // event reports: re-read here, on the same tick.
  nav_update_stick_gate();
  const int64_t now = esp_timer_get_time();
  if (drive_exit_until_us != 0 && now >= drive_exit_until_us) {
    // Asked to stop and the chair is still driving. Say so and stay put: the screen
    // has to keep agreeing with the chair, however much the user wants to leave. The
    // request stays latched, so a stop granted later is still their doing.
    drive_exit_until_us = 0;
    drive_exit_then_menu = false; // refused: no menu, even if it stops later
    entry_refused_show(kRefusedExit, kExitRefusedShowMs);
  }
  if (drive_wait_warn_us != 0 && now >= drive_wait_warn_us) {
    // A MibStatus has been and gone and the chair still is not driving. That is as
    // much as can be known this early, and it is enough to say so.
    drive_wait_warn_us = 0;
    entry_refused_show(kRefusedDriveNotGranted, kDriveRefusedShowMs);
  }
  if (drive_wait_until_us == 0 || now < drive_wait_until_us) {
    return; // not waiting on a request, or still inside its window
  }
  // Long since told the user; this is only about not leaving a live request behind.
  drive_wait_until_us = 0;
  drive_ask(rammp::DriveRequest::DISABLE);
}

static void drive_request_enter() {
  if (!mcb_ready()) {
    entry_refused_show(kRefusedDrive, kDriveRefusedShowMs);
    return;
  }
  const int64_t now = esp_timer_get_time();
  drive_ask(rammp::DriveRequest::ENABLE);
  drive_wait_warn_us = now + kDriveAnswerUs;
  drive_wait_until_us = now + kDriveWaitUs;
}

static void activate_drive() {
  if (lv_subject_get_int(&locked_subject) == 0 || lock_waiting) {
    return; // already driving, or already asked
  }
  if (!mcb_ready()) {
    lock_visual_rest();
    entry_refused_show(kRefusedDrive, kDriveRefusedShowMs);
    refusal_feedback();
    return;
  }
  // Before the request: from here the stick drives only once it has been let go.
  stick_wait_centre.store(true);
  lock_visual_wait();
  drive_request_enter();
}

static void drive_exit_ask(bool then_menu) {
  drive_ask(rammp::DriveRequest::DISABLE);
  drive_exit_requested = true;
  drive_exit_then_menu = then_menu;
  drive_exit_until_us = esp_timer_get_time() + kDriveAnswerUs;
}

static void nav_key_cb(lv_event_t *e) {
  auto *overlay = static_cast<lv_obj_t *>(lv_event_get_user_data(e));
  if (nav_menu_open == overlay) {
    nav_close_menu();
    return;
  }
  // While driving, the menu is the way off the Drive screen, and whether
  // driving stops is the MIB's call. So the key asks it to stop, and the menu
  // opens over the Locked screen once it has (drive_screen_follow_state). If
  // the MIB keeps driving, the Drive screen stays and its banner says so.
  if (lv_screen_active() == ui_DriveScreen && lv_subject_get_int(&locked_subject) == 0) {
    if (drive_exit_until_us == 0) {
      drive_exit_ask(true);
    }
    return;
  }
  // Push assist is the same: leaving its screen asks the MIB to end it, and the menu
  // opens once it has (push_assist_poll). If the MIB keeps it, the screen stays.
  if (mib_mode() == rammp::MibSystemState::PUSH_ASSIST) {
    push_assist_exit_then_open_menu();
    return;
  }
  nav_open_menu(overlay);
}

static void nav_band_cb(lv_event_t *) {
  // The push assist screen is left only through the MIB (nav_key_cb).
  if (mib_mode() == rammp::MibSystemState::PUSH_ASSIST) {
    refusal_feedback();
    return;
  }
  nav_home();
}

static void push_assist_poll() {
  const int64_t now = esp_timer_get_time();
  const bool in_push_assist =
      static_cast<rammp::MibSystemState>(lv_subject_get_int(&mib_state_subject)) ==
      rammp::MibSystemState::PUSH_ASSIST;
  if (push_assist_refused_input.exchange(false)) {
    refusal_feedback();
  }
  if (push_assist_wait_until_us != 0) {
    if (in_push_assist) {
      push_assist_wait_until_us = 0; // granted: the mode's own banner is up
    } else if (now >= push_assist_wait_until_us) {
      push_assist_wait_until_us = 0;
      entry_refused_show(kRefusedPushAssist, kDriveRefusedShowMs);
    }
  }
  const int64_t since = push_assist_exit_since_us.load();
  if (since == 0) {
    return;
  }
  if (!in_push_assist) {
    // Left. The burger key asked for the menu, over the Locked screen it is on.
    push_assist_exit_since_us.store(0);
    if (push_assist_exit_then_menu) {
      if (NavChrome *c = nav_chrome_of(lv_screen_active())) {
        nav_open_menu(c->overlay);
      }
    }
    push_assist_exit_then_menu = false;
  } else if (now - since >= kDriveAnswerUs) {
    // Refused: the screen stays, and says so the way any refused press does.
    push_assist_exit_since_us.store(0);
    push_assist_exit_then_menu = false;
    refusal_feedback();
  }
}

static void action_push_assist() {
  push_assist_ask();
  nav_home();
}

// --- end of the copy ----------------------------------------------------------------------------

// The menu and the screen loads, reduced to what they do to the state above. NewSide has the same.
void nav_open_menu(lv_obj_t *overlay) {
  if (nav_menu_open != nullptr) {
    return;
  }
  nav_menu_open = overlay;
  seen.events.push_back({'M', 1, 0});
  nav_update_stick_gate();
}
void nav_close_menu() {
  if (nav_menu_open == nullptr) {
    return;
  }
  nav_menu_open = nullptr;
  seen.events.push_back({'M', 0, 0});
  nav_update_stick_gate();
}
void arrive(lv_obj_t *screen) {
  active_screen = screen;
  fading_in = nullptr;
  nav_close_menu();
  if (std::exchange(nav_menu_on_arrival, false)) {
    nav_open_menu(&menu_overlay);
  }
  nav_update_stick_gate();
}
void _ui_screen_change(lv_obj_t **target, int animation, uint32_t, int, void (*)()) {
  seen.events.push_back({'S', static_cast<int>((*target)->screen), animation});
  if (animation == LV_SCREEN_LOAD_ANIM_NONE) {
    arrive(*target);
  } else {
    fading_in = *target;
  }
}
void nav_home() {
  nav_close_menu();
  _ui_screen_change(lv_subject_get_int(&locked_subject) != 0 ? &ui_LockedScreen : &ui_DriveScreen,
                    LV_SCREEN_LOAD_ANIM_FADE_ON, kHomeFadeMs, 0, nullptr);
}

} // namespace

namespace drive_test {

void legacy_do(const Inputs &in, Op op) {
  now_us = in.now_us;
  mib_state_subject.value = in.mib_state;
  rtps_link_subject.value = in.link;
  estop_subject.value = in.estop;
  seat_control_target = in.swivel ? SeatStick::SWIVEL : SeatStick::SEAT;
  lv_event_t event{&menu_overlay};
  switch (op) {
  case Op::TICK:
    drive_wait_poll();
    push_assist_poll();
    break;
  case Op::UNLOCK_HOLD:
    if (unlock_applies()) {
      activate_drive();
    }
    break;
  case Op::UNLOCK_CALL:
    activate_drive();
    break;
  case Op::EXIT_HOLD:
    drive_exit_ask(false);
    break;
  case Op::MENU_KEY:
    nav_key_cb(&event);
    break;
  case Op::HOME_KEY:
    nav_band_cb(&event);
    break;
  case Op::PROFILE:
    drive_publish();
    break;
  case Op::PUSH_ASSIST_TILE:
    action_push_assist();
    break;
  case Op::PUSH_ASSIST_EXIT:
    push_assist_exit();
    break;
  case Op::WRONG_INPUT:
    push_assist_refused_input.store(true);
    break;
  case Op::TIMER:
    if (seen.timer) {
      seen.timer = false;
      unlock_advance_cb(&the_timer);
    }
    break;
  case Op::SHOWN:
    if (fading_in != nullptr) {
      arrive(fading_in);
    }
    break;
  case Op::GO_SEAT:
    arrive(&seat_screen);
    break;
  case Op::GO_SEAT_CONTROL:
    ui_SeatControlScreen = &seat_control_screen;
    arrive(&seat_control_screen);
    break;
  case Op::GO_OTHER:
    arrive(&other_screen);
    break;
  case Op::COUNT:
    break;
  }
}

Seen legacy_seen() {
  seen.screen = active_screen->screen;
  seen.menu = nav_menu_open != nullptr;
  seen.locked = locked_subject.value != 0;
  seen.ring_waiting = lock_waiting;
  seen.drives = stick_drives.load();
  seen.seat = static_cast<int>(stick_seat.load());
  seen.wait_centre = stick_wait_centre.exchange(false);
  seen.menu_on_arrival = nav_menu_on_arrival;
  Seen out = seen;
  seen.events.clear();
  return out;
}

} // namespace drive_test
