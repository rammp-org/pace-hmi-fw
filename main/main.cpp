/**
 * @file m5stack_tab5_example.cpp
 * @brief M5Stack Tab5 BSP Example
 *
 * This example demonstrates the comprehensive functionality of the M5Stack Tab5
 * development board including display, touch, audio, camera, IMU, power management,
 * and communication interfaces.
 */

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <fstream>
#include <mutex>
#include <numeric>
#include <optional>
#include <stdlib.h>
#include <sys/time.h>
#include <tuple>
#include <vector>

#include "m5stack-tab5.hpp"

#include "da7280.hpp"
#include "drv2605.hpp"

#include "kalman_filter.hpp"
#include "madgwick_filter.hpp"
#include "simple_lowpass_filter.hpp"

#include "ui.h"
// The chrome (DriveBand, ErrorBanner, TopBar, MenuKey, MenuOverlay) is made of
// SquareLine *components*, so their children are reached by index
// through ui_comp_get_child() rather than by a ui_* global.
#include "components/ui_comp_driveband.h"
#include "components/ui_comp_errorbanner.h"
#include "components/ui_comp_topbar.h"

#include "sample_ui_home.h"

#include "button.hpp"
#include "continuous_adc.hpp"
#include "joystick.hpp"
#include "keypad_input.hpp"
#include "oneshot_adc.hpp"

#include "actions_spec.h"
#include "boot_logo.h"
#include "hmi_estop.hpp"
#include "joystick_cal.hpp"
#include "log_capture.hpp"
#include "log_view.hpp"
#include "remote_ui.hpp"
#include "rtps_comms.hpp"
#include "selftest.hpp"
#include "protobob.hpp"
#include "settings.hpp"
#include "storage.hpp"

#include "driver/ppa.h"
#include "esp_cache.h"
#include "esp_heap_caps.h"
#include "esp_lcd_mipi_dsi.h"
#include "esp_system.h"
#include "esp_timer.h"

using namespace std::chrono_literals;

static std::vector<uint8_t> audio_bytes;

static std::recursive_mutex lvgl_mutex;

// ---------------------------------------------------------------------------
// Frame-rate instrumentation: a bench switch, off in every build that ships.
//
// Reports over serial rather than the LVGL perf overlay, so throughput can be
// measured without eyes on the panel. RENDER_START/RENDER_READY fire only when
// LVGL actually rasterizes, so these numbers are real frame cost -- REFR_*
// would tick even on an idle screen and read as a meaningless "infinite fps".
//
// kFpsStress forces a full-screen invalidation every LVGL cycle. Without it a
// static SquareLine screen invalidates nothing and renders nothing, which
// measures the redraw path not at all. With it we get sustained worst case.
// ---------------------------------------------------------------------------
static constexpr bool kFpsInstrument = false;
static constexpr bool kFpsStress = false;
static std::atomic<uint32_t> fps_frames{0};
static std::atomic<uint64_t> fps_render_us_total{0};
static std::atomic<uint32_t> fps_render_us_max{0};
static int64_t fps_render_start_us = 0;

static void fps_render_start_cb(lv_event_t *) { fps_render_start_us = esp_timer_get_time(); }

static void fps_render_ready_cb(lv_event_t *) {
  const uint32_t us = static_cast<uint32_t>(esp_timer_get_time() - fps_render_start_us);
  fps_frames.fetch_add(1, std::memory_order_relaxed);
  fps_render_us_total.fetch_add(us, std::memory_order_relaxed);
  uint32_t prev = fps_render_us_max.load(std::memory_order_relaxed);
  while (us > prev && !fps_render_us_max.compare_exchange_weak(prev, us)) {
  }
}

// Subjects (observer pattern) feeding the Settings-screen axis bars; static
// lifetime because the bound observers keep pointers to them
static lv_subject_t adc_x_subject;
static lv_subject_t adc_y_subject;
static lv_subject_t adc_twist_subject;
// The MIB's state, as reported over RTPS. The joystick is a slave here: this holds
// whatever the MIB last said, and every DriveBand on every screen follows it. One
// subject, because MibSystemState answers both of a panel's labels - where the message
// it replaced needed a drive status and a fault. Values are the rammp::MibSystemState
// enum from messages/mib_message.hpp.
static lv_subject_t mib_state_subject;
// Optional label overrides from the MCB. Empty means "use the enum's name",
// which is the normal path; a non-empty string replaces the text only, never
// the colour. String subjects need their own storage plus a previous-value
// buffer, same as the seat-function and haptic labels further down.
static lv_subject_t drive_text_subject;
static lv_subject_t state_text_subject;
static char drive_text_buf[rammp::kMcbTextLen];
static char drive_text_prev_buf[rammp::kMcbTextLen];
static char state_text_buf[rammp::kMcbTextLen];
static char state_text_prev_buf[rammp::kMcbTextLen];

// Drive-screen readouts the MCB owns: the big speed number, and the body and
// footer of the error banner. Speed is carried as tenths so the wire stays
// integer; the label formats it as N.N.
static lv_subject_t speed_tenths_subject;
static lv_subject_t error_text_subject;
static lv_subject_t error_footer_subject;
static char error_text_buf[rammp::kErrorTextLen];
static char error_text_prev_buf[rammp::kErrorTextLen];
static char error_footer_buf[rammp::kErrorFooterLen];
static char error_footer_prev_buf[rammp::kErrorFooterLen];

// Joystick button, mirrored out of the LVGL world so the ADC task can publish
// it alongside the stick position without taking the LVGL lock.
static std::atomic<bool> joy_button_pressed{false};

// Which drive mode the user picked on the DriveScreen. The HMI owns this - it
// is a question about what the person wants the stick to mean - and reports it
// to the MCB with every joystick sample. Mirrored into an atomic for the same
// reason as the button: the ADC task must not take the LVGL lock to read it.
static lv_subject_t drive_profile_subject;
static std::atomic<rammp::DriveProfile> drive_profile_published{rammp::DriveProfile::NORMAL};
// Sends the current drive request + profile; defined with the drive gestures.
static void drive_publish();

// Link health behind those two, polled from rtps_comms (RtpsLinkState). Drives
// the TopBar's RTPS indicator, and greys the status labels when it is not
// CONNECTED - a value we can no longer vouch for must not keep showing.
static lv_subject_t rtps_link_subject;
// 0/1 blink phase for the indicator, flipped by the same poll timer
static lv_subject_t rtps_blink_subject;
// The e-stop, as the screens read it (hmi_estop.hpp), set by the same poll timer:
// kEStopNone unless something stops driving. mcb_ready() and every warning banner
// read it first, so an engaged stop refuses drive and seat and says why.
enum : int32_t {
  kEStopNone = 0,
  kEStopLocal = 1,  // this HMI's switch; held until the MIB clears it
  kEStopRemote = 2, // the MIB says the stop is latched
  kEStopFault = 3,  // the switch input is not armed: no switch, no driving
  kEStopNoLink = 4, // rammp::kEStopNeedsMib and no EStop from the MIB
};
static lv_subject_t estop_subject;
// 1 while e-stop messages from the MIB's latch are arriving (estop::NodeStatus::latch_fresh):
// then they, not MibStatus, say whether the stop is latched. Set by the same poll timer.
static lv_subject_t estop_latch_fresh_subject;
static char estop_remote_text[rammp::kErrorTextLen]; // the MIB's "source: reason"

// GPIO48 test button: press count (bound to the ButtonCounter label) and
// current pressed state (drives the ButtonPanel background via an observer)
static lv_subject_t button_count_subject;
static lv_subject_t button_pressed_subject;

// Lock state. Declared up here with the other subjects because the unlock
// gesture and the nav layer both read it; the rest of the lock/unlock machinery
// lives in its own section further down, after the haptic and audio helpers it
// needs.
//
// 1 = locked, 0 = unlocked. The single source of truth for both padlock images
// and both labels, so a future "lock on request" is one set_locked(true) call
// and every bound widget follows.
static lv_subject_t locked_subject;
// Joystick -> LVGL keypad. Held at the *level* the stick is at: whichever
// LV_KEY_* direction it is deflected toward, or 0 when centered. Reporting a
// held key rather than a one-shot latch is what lets LVGL's own key repeat
// ([lv_indev.c] re-sends the key every long_press_repeat_time) walk the
// settings list while the stick stays pushed.
static std::atomic<uint32_t> joy_key{0};

// GPIO48 "select" stays edge-latched, unlike the directions: repeating ENTER
// would re-click the focused row every repeat period, which for the theme-toggle
// row means it strobes. Consumed by the indev read.
static std::atomic<bool> select_key{false};
// A direction held by the remote UI channel (remote_ui.cpp); 0 = none. The ADC
// task recomputes joy_key from the real stick every cycle, so a direction
// written straight into joy_key lasted at most 33 ms and a keypad read could
// miss it. This one outlasts that until the channel lets go.
static std::atomic<uint32_t> remote_key{0};
// The last direction the stick engaged, kept until the keypad has read it. A
// quick flick can engage and release inside one ADC period plus one keypad read,
// and the read would then only ever see joy_key at rest -- a flick the stick
// felt and the UI never did.
static std::atomic<uint32_t> joy_flick{0};

// An indev can own exactly one group, so the joystick's group follows the
// active screen. The swap happens on LV_EVENT_SCREEN_LOADED, so it covers
// every route between the screens.
// "This object covers what is behind it" -- see strip_redundant_backgrounds.
// LVGL leaves the USER flags for exactly this; nothing in the export uses them.
// LVGL 9.6 deprecates lv_obj_set_flag/has_flag but has no setter for USER flags yet:
// both still work, and with LV_USE_LOG off their deprecation notice compiles away.
static constexpr lv_obj_flag_t kOverlayFlag = LV_OBJ_FLAG_USER_1;

// Kept out of the overdraw pass, and kept opaque whatever the theme says.
static void keep_overlay_fill(lv_obj_t *obj) {
  lv_obj_set_flag(obj, kOverlayFlag, true);
  lv_obj_set_style_bg_opa(obj, LV_OPA_COVER, LV_PART_MAIN);
}

static lv_indev_t *joystick_indev = nullptr;
static lv_group_t *joystick_group = nullptr;
static lv_group_t *menu_group = nullptr;         // the menu overlay's rows
static lv_group_t *seat_group = nullptr;         // seat screen, function buttons page
static lv_group_t *seat_adjust_group = nullptr;  // seat screen, adjustment page
static lv_group_t *rd_group = nullptr;           // the bench gate's PIN keypad
static lv_group_t *seat_control_group = nullptr; // SeatControlScreen: its back button

// Two of the UI Settings rows; the third is brightness_subject. Up here because
// rtps_poll_cb keeps the theme row in step and the menu reads the slide. Each
// observer (app_main) applies and saves its value.
static lv_subject_t theme_subject;             // 0 = dark (UI_THEME_DEFAULT), 1 = day
static lv_subject_t menu_slide_subject;        // 0 = the menu appears at once, 1 = it slides
static lv_subject_t flip_subject;              // 1 = the panel is turned 180 degrees
static lv_subject_t stick_sensitivity_subject; // 1..10, see stick_key_thresholds
static lv_subject_t stick_invert_x_subject;    // 1 = left and right swap over
static lv_subject_t stick_invert_y_subject;    // 1 = forward and back swap over
static lv_subject_t stick_swap_subject;        // 1 = the stick's X and Y trade places
static lv_subject_t sounds_subject;            // 0 = the clicks and refusals are silent
static lv_subject_t estop_pin_subject;         // EStopPin: which header pin the switch is on
static lv_subject_t estop_type_subject;        // EStopContact: NO or NC
static lv_subject_t drive_start_subject;       // kDriveStart*: what the Locked screen's hold is

// UI Settings "Start driving": which hold on the Locked screen asks the MIB to drive.
enum : int32_t {
  kDriveStartStick = 0,  // push the stick forward and hold it (the default)
  kDriveStartButton = 1, // hold the stick button
};

// What the ADC task needs of those, as plain atomics it can read without the
// LVGL lock. Written by setting_store_observer.
static std::atomic<int> stick_sensitivity{SETTINGS_STICK_SENSITIVITY_MAX - 1};
static std::atomic<bool> stick_invert_x{false};
static std::atomic<bool> stick_invert_y{false};
static std::atomic<bool> stick_swap{false};
// UI Settings "Sounds". Read by play_click from the touch task as well as LVGL's.
static std::atomic<bool> sounds_on{true};

// The burger menu's overlay while it is up, else null. Up here because the
// hold gestures ask whether it is open before they apply.
static lv_obj_t *nav_menu_open = nullptr;

// Whether the stick may drive the chair right now: the Drive screen is up, the
// menu is shut and drive is active. Written on the LVGL task by
// nav_update_stick_gate, read by the ADC task, which sends the MCB a centred
// stick whenever it is false.
static std::atomic<bool> stick_drives{false};

// Set when the Locked screen asks the MIB to drive, cleared by the ADC task once the
// stick is back in its dead zone; the MCB gets a centred stick until then (issue #11).
// A stick still held forward from the push that asked to drive must not become a
// full-speed drive the moment the MIB grants it.
static std::atomic<bool> stick_wait_centre{false};

// The stick outside its dead zones (every axis reads exactly 0 inside them), as last read.
// Written by the ADC task, read by ProtoBOB: a running base move stops when the stick moves.
static std::atomic<bool> stick_off_centre{false};

// Whether the MIB is in AUTONOMOUS, where touching the stick hands control back
// (rammp-rtps#14). The HMI is locked then, so without this the stick goes out
// centred and only the button would reach the MIB. Written by the MibStatus
// handler, read by the ADC task.
static std::atomic<bool> stick_takes_over{false};

// Whether the MIB is in PUSH_ASSIST (rammp-rtps#18): an assistant drives from the push
// handle, and the input "Start driving" names ends it -- any stick movement, or a press
// of the button (push_assist_exit). Written by the MibStatus handler, read by the ADC
// task; cleared with the link, like stick_takes_over.
static std::atomic<bool> push_assist{false};
// "Start driving" is Button, for the tasks that cannot read drive_start_subject.
// Written by setting_store_observer.
static std::atomic<bool> drive_start_button{false};

// A push or a press spent on a MIB mode instead of on the UI. Any input ends
// AUTONOMOUS. PUSH_ASSIST is a screen of its own: the "Start driving" input asks to
// leave it and the other one is refused, so neither reaches the UI. Any task.
static bool stick_ends_mode() { return stick_takes_over.load() || push_assist.load(); }
static bool button_ends_mode() { return stick_takes_over.load() || push_assist.load(); }
// An input push assist does not take, from a task that cannot sound the refusal;
// push_assist_poll does, on the LVGL task.
static std::atomic<bool> push_assist_refused_input{false};

// Whether the stick button's current press began in a mode it ends (button_ends_mode).
// That press is spent on ending it: it still reaches the MIB, but it neither selects
// nor counts as a hold, even once the MIB is back in IDLE, until it is let go. LVGL lock.
static bool button_takes_over = false;
// Which topic the stick moves the seat on right now (SeatControlScreen).
// SeatControlScreen up, the menu shut and the MIB idle; NONE otherwise. Written by
// nav_update_stick_gate like stick_drives, read by the ADC task.
static std::atomic<SeatStick> stick_seat{SeatStick::NONE};
// What SeatControlScreen was opened for: Seat or Swivel on the Seat screen. LVGL task.
static SeatStick seat_control_target = SeatStick::SEAT;

// Defined with the burger menu (see "The burger menu, and moving around with
// the joystick"); declared here for the screens and gestures above it.
static void nav_use_group(lv_group_t *g, const lv_obj_t *screen);
static void nav_arrive(const lv_obj_t *screen);
static void nav_mirror_states(lv_obj_t *obj);
// Open the menu on the next screen to load: the burger key on Drive asks the
// MIB to stop first, and the menu follows once it has, over the Locked screen.
static bool nav_menu_on_arrival = false;
static void nav_to_key();
static void nav_home();
static void nav_focus_ring(lv_obj_t *obj);
static void nav_update_stick_gate();

// ProtoBOB (Skunk Works): the test drive screen, protobob.hpp. Defined with the Base poses,
// whose status it shares. All LVGL task.
static bool protobob_on = false;               // the Skunk Works switch, kept in protobob.txt
static lv_obj_t *ui_ProtoBobScreen = nullptr;  // built on first use, then kept
static bool protobob_ready();                  // the unlock hold may release the brakes now
static void protobob_release();                // ... and it completed
static void protobob_brake(bool then_menu);    // DISABLE / BRAKE, the stick's top button
static void protobob_follow_state();           // drive_screen_follow_state, ProtoBOB's way
static void protobob_open();                   // the screen up
static void nav_attach_chrome(lv_obj_t *key, lv_obj_t *overlay, lv_obj_t *band);
static void nav_ring_style(lv_obj_t *obj, int32_t width, int32_t pad);
static void screen_loaded_cb(lv_event_t *e);

// The Locked screen says what the hold does: drive, or in ProtoBOB release the brakes.
static void drive_hint_refresh() {
  const bool stick = settings_get(SETTINGS_PARAM_DRIVE_START) == kDriveStartStick;
  if (ui_DriveHint == nullptr) {
    return;
  }
  if (protobob_on) {
    lv_label_set_text(ui_DriveHint, stick ? "Push & hold to release brakes" : "Hold the button to release brakes");
  } else {
    lv_label_set_text(ui_DriveHint,
                      stick ? rammp::kHmiDriveHintStick : rammp::kHmiDriveHintButton);
  }
}

// HAPTIC TEST settings row -> kHapticBuzzDuration of vibration.
//
// Set by init_haptic() once the DRV2605 answers, and left null if it does not,
// so the button is inert rather than fatal on a board with no motor fitted.
// The DRV2605 plays the armed waveform on its own once START is written, so
// this is a single I2C write and the LVGL task is never held for the duration.
// espp::I2c and BasePeripheral are both mutex-protected, so sharing the bus
// with the IMU/touch/expander traffic from other tasks is safe.
static espp::Drv2605 *haptic = nullptr;
// Raw register reads from the same DRV2605, for the self test: the espp driver
// covers playback but not the STATUS and GO registers a diagnostic is read back
// through. Set by init_haptic, alongside `haptic`.
static std::function<bool(uint8_t, uint8_t, uint8_t *, size_t)> drv2605_read_register;

// One ALERT_1000MS effect per sequencer slot, so the buzz lasts one second per
// slot. Keep kHapticBuzzDuration in step with kHapticBuzzSlots: it is what the
// label countdown runs on, and a mismatch shows up as a label that clears
// before the motor stops (or lingers after it).
static constexpr uint8_t kHapticBuzzSlots = 2;
static_assert(kHapticBuzzSlots < 8, "need a sequencer slot left for END");
static constexpr auto kHapticBuzzDuration = kHapticBuzzSlots * 1000ms;

// The VIBRATING label the old HAPTIC TEST row swapped to went with that row:
// "Haptic test" is a Skunk Works slot now (action_haptic_test), and the slot
// tiles carry no running state. kHapticBuzzDuration is still what the motor is
// armed for.

// Arms `slots` copies of `w` (plus the END marker) and fires the sequencer.
// The DRV2605 has exactly one waveform sequence, so every caller re-arms before
// starting rather than relying on whatever the previous one left in the slots —
// otherwise the unlock's single click and the HAPTIC TEST buzz would overwrite
// each other. Returns false (having logged) if there is no motor or the I2C
// burst fails, so callers can leave their own UI alone.
//
// Cheap enough for the LVGL task: slots+2 register writes at 400 kHz, and the
// DRV2605 plays the sequence on its own once START is written.
static bool haptic_play(espp::Drv2605::Waveform w, uint8_t slots) {
  if (!haptic) {
    return false; // no motor on this board (init_haptic already logged why)
  }
  std::error_code ec;
  for (uint8_t slot = 0; slot < slots; slot++) {
    if (!haptic->set_waveform(slot, w, ec)) {
      fmt::print("DRV2605 set_waveform failed: {}\n", ec.message());
      return false;
    }
  }
  if (!haptic->set_waveform(slots, espp::Drv2605::Waveform::END, ec)) {
    fmt::print("DRV2605 set_waveform failed: {}\n", ec.message());
    return false;
  }
  if (!haptic->start(ec)) {
    fmt::print("DRV2605 start failed: {}\n", ec.message());
    return false;
  }
  return true;
}

// The "FPS counter" Skunk Works slot -> LVGL's built-in perf overlay
// (lv_sysmon), which already renders FPS/CPU on the sys layer above every
// screen. Wired here rather than through a SquareLine CALL FUNCTION event so it
// needs no round trip through the design tool; either way import_ui.ps1's
// mirror never touches main.cpp.
static void fps_toggle() {
  static bool shown = false;
  shown = !shown;
  if (shown) {
    lv_sysmon_show_performance(lv_display_get_default());
  } else {
    lv_sysmon_hide_performance(lv_display_get_default());
  }
}

// Observer for the button counter's colour. There's no built-in binding for a
// style property, so the widget work happens here; the observer is bound to the
// object, so it dies with it.
static void gpio48_panel_observer(lv_observer_t *observer, lv_subject_t *subject) {
  lv_obj_t *label = lv_observer_get_target_obj(observer);
  // "not pressed" is the *current theme's* text colour, not a hardcoded white —
  // SquareLine registered this property as themeable, so reading the theme keeps
  // the count correct after a dark/day switch.
  lv_obj_set_style_text_color(label,
                              lv_subject_get_int(subject)
                                  ? lv_palette_main(LV_PALETTE_BLUE)
                                  : lv_color_hex(ui_get_theme_value(_ui_theme_color_text)),
                              LV_PART_MAIN);
}

/////////////////////////////////////////////////////////////////////////////
// MCB status panel
//
// One observer serves both labels on every DriveBand instance. It sets
// the text (from the shared spec, so the MCB's logs and these labels use the
// same words) and the colour — a style property, which has no built-in
// binding, hence an observer rather than lv_label_bind_text.
/////////////////////////////////////////////////////////////////////////////

// Which enum a label is showing. Passed as observer user_data; non-const
// because lv_subject_add_observer_obj takes a void*.
enum class StatusKind { kDriveStatus, kState };
static StatusKind kDriveStatusKind = StatusKind::kDriveStatus;
static StatusKind kStateKind = StatusKind::kState;

static constexpr uint32_t kStatusOrange = 0xFF8C00; // network up, nothing peering
// Shown instead of a stale drive-status/state: the MCB has gone quiet, so the
// last value it sent is no longer something the HMI can stand behind.
static constexpr const char *kStatusUnknownText = "---";

// Bound to both the label's own value subject and rtps_link_subject, so it is
// re-run either when the MCB says something new or when the link changes. The
// subject argument is therefore ignored: whichever one fired, the answer
// depends on both.
static void mcb_status_label_observer(lv_observer_t *observer, lv_subject_t *) {
  lv_obj_t *label = lv_observer_get_target_obj(observer);
  const auto kind = *static_cast<const StatusKind *>(lv_observer_get_user_data(observer));
  // Theme colours, not literals: the day theme's green and red are darker, so
  // they still read on white. Re-run on a theme switch (rtps_poll_cb notifies).
  const lv_color_t ok = lv_color_hex(ui_get_theme_value(_ui_theme_color_ok));
  const lv_color_t alert = lv_color_hex(ui_get_theme_value(_ui_theme_color_alert));
  const lv_color_t muted = lv_color_hex(ui_get_theme_value(_ui_theme_color_text_muted));
  auto show = [label](const char *text, lv_color_t colour) {
    lv_label_set_text(label, text);
    lv_obj_set_style_text_color(label, colour, LV_PART_MAIN);
  };

  const bool connected = static_cast<RtpsLinkState>(lv_subject_get_int(&rtps_link_subject)) ==
                         RtpsLinkState::CONNECTED;
  const auto state = static_cast<rammp::MibSystemState>(lv_subject_get_int(&mib_state_subject));

  // DRIVE is two words, per spec: ACTIVE in green while the chair is driving,
  // LOCKED in red whenever it is not -- locked here, a fault, the link down, or
  // the MIB simply not enabled. It is the one thing the user has to act on
  // before anything moves, and the spec gives it the alert colour for that.
  // Locked outranks everything: the chair does not drive until it is asked to,
  // whatever the MIB says. SHARED drives from the Drive screen like ENABLED, and
  // in AUTONOMOUS another node drives while the HMI stays locked. The full word,
  // not "AUTO", which is a drive mode (446 of the cell's 468 px). In PUSH_ASSIST an
  // assistant drives from the handle, the HMI locked the same way.
  if (kind == StatusKind::kDriveStatus) {
    const bool unlocked = lv_subject_get_int(&locked_subject) == 0 && connected;
    if (connected && state == rammp::MibSystemState::AUTONOMOUS) {
      show("AUTONOMOUS", ok);
    } else if (connected && state == rammp::MibSystemState::PUSH_ASSIST) {
      show("PUSH ASSIST", ok);
    } else if (unlocked && protobob_on) {
      // ProtoBOB: unlocked is the brakes off. DRIVING once ENABLE is granted, else ACTIVE
      // (the poses and the seat move; the stick does not).
      show(state == rammp::MibSystemState::ENABLED || state == rammp::MibSystemState::SHARED
               ? "DRIVING"
               : "ACTIVE",
           ok);
    } else if (unlocked && state == rammp::MibSystemState::SHARED) {
      show("SHARED", ok);
    } else if (unlocked && state == rammp::MibSystemState::ENABLED) {
      show("ACTIVE", ok);
    } else {
      show("LOCKED", alert);
    }
    return;
  }

  // STATE: no live link means no current answer, whatever arrived last.
  if (!connected) {
    show(kStatusUnknownText, muted);
    return;
  }
  // The MIB's own wording wins when it sends one ("M2 ERROR"); the colour still
  // comes from the state, so it can say anything and still read as a fault.
  const char *override_text = lv_subject_get_string(&state_text_subject);
  const bool overridden = override_text != nullptr && override_text[0] != '\0';
  switch (state) {
  case rammp::MibSystemState::IDLE:
  case rammp::MibSystemState::ENABLED:
  case rammp::MibSystemState::AUTONOMOUS:
  case rammp::MibSystemState::SHARED:
  case rammp::MibSystemState::PUSH_ASSIST:
    show(overridden ? override_text : "OK", ok);
    return;
  case rammp::MibSystemState::INITIALIZING:
    // Not a fault and not yet OK. "STARTING" rather than the enum's name, which
    // does not fit the cell.
    show(overridden ? override_text : "STARTING", muted);
    return;
  case rammp::MibSystemState::ERROR:
    show(overridden ? override_text : "ERROR", alert);
    return;
  case rammp::MibSystemState::ESTOP:
    show(overridden ? override_text : "E-STOP", alert);
    return;
  default:
    // A value this firmware does not know -- what a MIB running ahead of it
    // sends. Neutral, per rammp-rtps#14; mcb_ready() still refuses it.
    show(overridden ? override_text : kStatusUnknownText, muted);
    return;
  }
}

// Binds one DriveBand instance's two labels to the two subjects. Called once
// per instance at startup, and again by the *_ensure function of each screen
// built on demand, since destroying a screen takes its bindings with it.
static void bind_status_panel(lv_obj_t *panel) {
  if (panel == nullptr) {
    return;
  }
  lv_obj_t *drive_label = ui_comp_get_child(panel, UI_COMP_DRIVEBAND_DRIVECELL_DRIVEVALUE);
  lv_obj_t *state_label = ui_comp_get_child(panel, UI_COMP_DRIVEBAND_STATECELL_STATEVALUE);
  lv_subject_add_observer_obj(&mib_state_subject, mcb_status_label_observer, drive_label,
                              &kDriveStatusKind);
  lv_subject_add_observer_obj(&mib_state_subject, mcb_status_label_observer, state_label,
                              &kStateKind);
  // Further observers, so losing the link or receiving a new override repaints
  // them even though the enum said nothing new. All are object-bound and die
  // with the label.
  lv_subject_add_observer_obj(&rtps_link_subject, mcb_status_label_observer, drive_label,
                              &kDriveStatusKind);
  lv_subject_add_observer_obj(&rtps_link_subject, mcb_status_label_observer, state_label,
                              &kStateKind);
  lv_subject_add_observer_obj(&drive_text_subject, mcb_status_label_observer, drive_label,
                              &kDriveStatusKind);
  lv_subject_add_observer_obj(&state_text_subject, mcb_status_label_observer, state_label,
                              &kStateKind);
  // The drive cell reads LOCKED while locked, so it re-runs on that too.
  lv_subject_add_observer_obj(&locked_subject, mcb_status_label_observer, drive_label,
                              &kDriveStatusKind);
}

/////////////////////////////////////////////////////////////////////////////
// Joystick mapping
//
// How far each axis travels is measured per unit (joystick_cal.cpp, the
// CALIBRATE button on the JoystickTest screen). What is done with that travel
// is fixed here.
/////////////////////////////////////////////////////////////////////////////

// X/Y are one circular gimbal, so their per-axis deadbands are 0 and the
// deadzone lives on the vector radius instead. The APEM HF44S10 has a square
// gate, but the output stays CIRCULAR: a corner reads ~(0.71, 0.71) rather
// than (1, 1), so the MCB never sees a speed above 1.
static constexpr float kStickCenterDeadzoneRadius = 0.10f;
static constexpr float kStickRangeDeadzone = 0.05f;
// Twist is a separate pot on its own axis, so it carries its own deadbands.
static constexpr float kTwistCenterDeadbandMv = 60.0f;
static constexpr float kTwistRangeDeadbandMv = 40.0f;

// AXIS WIRING: the gimbal pots are cross-wired relative to the channel names.
// ADC1_CH1 (GPIO17) is the HORIZONTAL axis and reads higher to the right, so
// it feeds the joystick's X with no inversion. ADC1_CH0 (GPIO16) is the
// VERTICAL axis and reads *lower* moving up, so it feeds Y with invert_output
// — after which +Y is up, as the rest of the code assumes. Twist reads higher
// clockwise. Fixed here so every consumer (UI bars, the keypad, RTPS)
// sees correct axes without compensating itself; joystick_cal.cpp's step
// prompts rely on the same directions.
static espp::FloatRangeMapper::Config stick_horizontal_config(const JoystickCal &cal) {
  const JoystickAxisCal &a = cal[JOY_HORIZONTAL];
  return {.center = a.center_mv, .minimum = a.min_mv, .maximum = a.max_mv};
}

static espp::FloatRangeMapper::Config stick_vertical_config(const JoystickCal &cal) {
  const JoystickAxisCal &a = cal[JOY_VERTICAL];
  return {.center = a.center_mv, .minimum = a.min_mv, .maximum = a.max_mv, .invert_output = true};
}

static espp::FloatRangeMapper::Config stick_twist_config(const JoystickCal &cal) {
  const JoystickAxisCal &a = cal[JOY_TWIST];
  return {.center = a.center_mv,
          .center_deadband = kTwistCenterDeadbandMv,
          .minimum = a.min_mv,
          .maximum = a.max_mv,
          .range_deadband = kTwistRangeDeadbandMv};
}

static void stick_apply_cal(espp::Joystick &stick, const JoystickCal &cal) {
  stick.set_calibration(stick_horizontal_config(cal), stick_vertical_config(cal),
                        kStickCenterDeadzoneRadius, kStickRangeDeadzone);
  stick.set_z_calibration(stick_twist_config(cal));
}

/////////////////////////////////////////////////////////////////////////////
// TopBar RTPS indicator
/////////////////////////////////////////////////////////////////////////////

static constexpr uint32_t kRtpsPollMs = 250;

// Bound to rtps_link_subject and rtps_blink_subject both; reads both regardless
// of which one fired.
static void rtps_label_observer(lv_observer_t *observer, lv_subject_t *) {
  lv_obj_t *label = lv_observer_get_target_obj(observer);
  const auto state = static_cast<RtpsLinkState>(lv_subject_get_int(&rtps_link_subject));

  uint32_t color = ui_get_theme_value(_ui_theme_color_alert);
  bool blink = false;
  switch (state) {
  case RtpsLinkState::ETH_FAILED: // no hardware and no link are both "there is
  case RtpsLinkState::LINK_DOWN:  // no network", and neither is worth blinking
    color = ui_get_theme_value(_ui_theme_color_alert);
    break;
  case RtpsLinkState::NO_IP:
    color = kStatusOrange;
    break;
  case RtpsLinkState::NO_PEER: // link is fine, nobody is talking - the one
    color = kStatusOrange;     // state worth drawing the eye to
    blink = true;
    break;
  case RtpsLinkState::CONNECTED:
    // The theme's green, not a literal: the day theme's is darker, so it
    // still reads against white.
    color = ui_get_theme_value(_ui_theme_color_ok);
    break;
  }
  lv_obj_set_style_text_color(label, lv_color_hex(color), LV_PART_MAIN);
  // Blink on opacity rather than colour: the label keeps its size so nothing in
  // the bar reflows, and it reads the same against either theme.
  const bool visible = !blink || lv_subject_get_int(&rtps_blink_subject) != 0;
  lv_obj_set_style_text_opa(label, visible ? LV_OPA_COVER : LV_OPA_TRANSP, LV_PART_MAIN);
}

static void bind_rtps_label(lv_obj_t *bar) {
  if (bar == nullptr) {
    return;
  }
  // The bar's own RTPS label. The spec's battery percentage took the old
  // label's place, and this used to colour and blink that instead.
  lv_obj_t *label = ui_comp_get_child(bar, UI_COMP_TOPBAR_RTPS);
  lv_subject_add_observer_obj(&rtps_link_subject, rtps_label_observer, label, nullptr);
  lv_subject_add_observer_obj(&rtps_blink_subject, rtps_label_observer, label, nullptr);
}

/////////////////////////////////////////////////////////////////////////////
// DriveScreen: speed readout and the error banner
/////////////////////////////////////////////////////////////////////////////

/////////////////////////////////////////////////////////////////////////////
// DriveScreen: drive-mode selection
//
// Three plain LVGL buttons, so they are already touch-clickable; all this adds
// is what a tap means and which one looks selected. Deliberately touch-only:
// the joystick is busy driving on this screen, and stealing left/right for menu
// navigation is exactly the class of bug that made pulling back exit the
// screen.
/////////////////////////////////////////////////////////////////////////////

// Paired with the button that selects it, so one callback serves all three.
static rammp::DriveProfile kProfileHigh = rammp::DriveProfile::HIGH;
static rammp::DriveProfile kProfileNormal = rammp::DriveProfile::NORMAL;
static rammp::DriveProfile kProfileLow = rammp::DriveProfile::LOW;

static void drive_profile_click_cb(lv_event_t *e) {
  const auto *mode = static_cast<const rammp::DriveProfile *>(lv_event_get_user_data(e));
  // Ask, do not assume: drive_profile_subject is what the MIB reports, and it is fed
  // from MibStatus.active_profile. Setting it here would highlight a button the chair
  // may refuse, which is the one thing these three must not do.
  drive_profile_published.store(*mode);
  drive_publish();
}

// Highlights the button whose mode the MIB reports: CHECKED, which the design
// draws as the negative of the resting button (spec: Button states), themed
// both ways. All three are drawn at rest, so nothing is lit until the MIB says.
static void drive_mode_button_observer(lv_observer_t *observer, lv_subject_t *subject) {
  lv_obj_t *button = lv_observer_get_target_obj(observer);
  const auto mine = *static_cast<const rammp::DriveProfile *>(lv_observer_get_user_data(observer));
  const bool selected = static_cast<rammp::DriveProfile>(lv_subject_get_int(subject)) == mine;
  lv_obj_set_state(button, LV_STATE_CHECKED, selected);
}

static void bind_drive_profile_button(lv_obj_t *button, rammp::DriveProfile *mode) {
  if (button == nullptr) {
    return;
  }
  lv_obj_add_event_cb(button, drive_profile_click_cb, LV_EVENT_CLICKED, mode);
  // The label takes the inverted colour with the button (pressed and checked).
  nav_mirror_states(button);
  lv_subject_add_observer_obj(&drive_profile_subject, drive_mode_button_observer, button, mode);
}

// Mirrors what the MIB reports out to the ADC task, which cannot take the LVGL lock,
// so the next DriveCommand carries the profile the chair actually took. It does not
// publish: the subject is fed from MibStatus now, and republishing on every sample
// would put a DriveCommand on the wire twice a second.
static void drive_mode_publish_observer(lv_observer_t *, lv_subject_t *subject) {
  drive_profile_published.store(static_cast<rammp::DriveProfile>(lv_subject_get_int(subject)));
}

// MibStatus.speed is metres per second; the label shows mph to one decimal.
// Any task: pure arithmetic, no LVGL.
static int32_t speed_display_tenths(float mps) {
  if (!std::isfinite(mps) || mps <= 0.0f) {
    return 0;
  }
  const auto tenths = std::lround(mps * rammp::kMphPerMps * 10.0f);
  return static_cast<int32_t>(std::clamp<long>(tenths, 0, rammp::kSpeedMaxTenths));
}

// The speed reaches the subject as tenths; the label wants "N.N". No built-in
// binding formats an integer that way, so this does the divide itself.
static void speed_label_observer(lv_observer_t *observer, lv_subject_t *subject) {
  // int32_t is long on this target, so narrow explicitly rather than hand a
  // long to a "%d" that -Werror=format would reject
  const int tenths =
      static_cast<int>(std::clamp<int32_t>(lv_subject_get_int(subject), 0, rammp::kSpeedMaxTenths));
  lv_label_set_text_fmt(lv_observer_get_target_obj(observer), "%d.%d", tenths / 10, tenths % 10);
}

// Runs on the LVGL task, so the subject writes are already covered by the lock
// lv_task_handler() is called under. Staleness has to be polled - nothing
// happens when a sample fails to arrive - so the blink phase rides along here
// rather than owning a second timer.
// Defined with the other draw-side helpers below; re-run whenever the theme
// changes, because _ui_switch_theme re-applies every registered themeable
// property -- including the BG_OPA this cleared -- and would otherwise put all
// the redundant fills straight back.
static void strip_all_overdraw();

// Every change of the link state goes to the serial log, and so to the
// LogScreen: the TopBar shows where the link is now, the log keeps when it
// changed. Warnings on the way down, info on the way up.
static void log_link_change(RtpsLinkState state) {
  static espp::Logger link_logger({.tag = "rtps_link", .level = espp::Logger::Verbosity::INFO});
  static std::optional<RtpsLinkState> last;
  if (last == state) {
    return;
  }
  const std::string meaning = rtps_comms_link_state_meaning(state);
  if (!last) {
    link_logger.info("{} ({})", rtps_comms_link_state_name(state), meaning);
  } else if (state > *last) {
    link_logger.info("{} -> {} ({})", rtps_comms_link_state_name(*last),
                     rtps_comms_link_state_name(state), meaning);
  } else {
    link_logger.warn("{} -> {} ({})", rtps_comms_link_state_name(*last),
                     rtps_comms_link_state_name(state), meaning);
  }
  last = state;
}

static void diag_poll();        // DiagnosticsScreen, further down
static void drive_wait_poll();  // DriveScreen entry, further down
static void push_assist_poll(); // push assist requests, with the burger key

// The e-stop into estop_subject, and every change into the log: the e-stop task
// itself never logs (it must not allocate), so this is where its history is kept.
static void estop_poll() {
  static espp::Logger estop_logger({.tag = "estop", .level = espp::Logger::Verbosity::INFO});
  const estop::NodeStatus s = hmi_estop.status();
  int32_t cause = kEStopNone;
  if (s.engaged) {
    cause = kEStopLocal;
  } else if (s.latch_engaged) {
    cause = kEStopRemote;
  } else if (!s.armed) {
    cause = kEStopFault;
  } else if (rammp::kEStopNeedsMib && !s.latch_fresh) {
    cause = kEStopNoLink;
  }

  static std::optional<estop::NodeStatus> last;
  auto shown = [](const estop::NodeStatus &e) {
    return std::tie(e.engaged, e.latch_engaged, e.armed, e.latch_fresh, e.input.gpio_num,
                    e.input.active_level, e.presses, e.clear_attempts_accepted,
                    e.clear_attempts_refused, e.rx_errors, e.tx_errors);
  };
  if (!last || shown(*last) != shown(s)) {
    const bool engaged = s.engaged || s.latch_engaged || !s.armed;
    const std::string line =
        fmt::format("engaged={} latch={} ('{}: {}') armed={} pin=GPIO{} {} latch_link={} "
                    "presses={} clear_attempts={}/{} (accepted/refused) rx_err={} tx_err={} "
                    "pub_seq={}",
                    s.engaged, s.latch_engaged ? "ENGAGED" : "NOT_ENGAGED", s.latch_source,
                    s.latch_reason, s.armed, static_cast<int>(s.input.gpio_num),
                    s.input.active_level == estop::ActiveLevel::LOW ? "NO" : "NC",
                    s.latch_fresh ? "fresh" : "silent", s.presses, s.clear_attempts_accepted,
                    s.clear_attempts_refused, s.rx_errors, s.tx_errors, s.pub_seq);
    if (engaged) {
      estop_logger.warn("{}", line);
    } else {
      estop_logger.info("{}", line);
    }
    last = s;
  }

  bool changed = cause != lv_subject_get_int(&estop_subject);
  if (cause == kEStopRemote) {
    char text[sizeof(estop_remote_text)];
    lv_snprintf(text, sizeof(text), rammp::kHmiEStopRemoteFmt, s.latch_source, s.latch_reason);
    if (std::strcmp(text, estop_remote_text) != 0) {
      std::memcpy(estop_remote_text, text, sizeof(text));
      changed = true;
    }
  }
  if (changed) {
    lv_subject_set_int(&estop_subject, cause);
  }
  const int32_t fresh = s.latch_fresh ? 1 : 0;
  if (fresh != lv_subject_get_int(&estop_latch_fresh_subject)) {
    lv_subject_set_int(&estop_latch_fresh_subject, fresh);
  }
}

static void rtps_poll_cb(lv_timer_t *) {
  const RtpsLinkState state = rtps_comms_link_state();
  log_link_change(state);
  lv_subject_set_int(&rtps_link_subject, static_cast<int32_t>(state));
  // A MIB that has gone quiet is not known to be in AUTONOMOUS any more (mib_mode
  // drops its banner too), so the stick and the button go back to the HMI's own use.
  if (state != RtpsLinkState::CONNECTED) {
    stick_takes_over.store(false);
    push_assist.store(false);
  }
  static uint32_t ticks = 0;
  // flip every other tick: a 500 ms half-period, i.e. a 1 Hz blink
  lv_subject_set_int(&rtps_blink_subject, static_cast<int32_t>((++ticks / 2) & 1u));
  estop_poll();      // first: everything below reads estop_subject
  diag_poll();       // diagnostics staleness rides the same 250 ms tick
  drive_wait_poll(); // and so does the wait for the MCB to enable driving
  push_assist_poll();

  // Defensive: if the RTPS label's text colour/opacity are registered as
  // themeable in the SquareLine project, ui_theme_set() re-applies the theme's
  // values over whatever this indicator last painted, and since the subject has
  // not changed nothing would repaint it — a solid state would keep the theme's
  // colour indefinitely (a blinking one would self-heal within 500 ms, which is
  // what makes the bug read as intermittent). Re-notifying on a theme change
  // takes the label back either way, so this stays correct whichever way the
  // export sets those two properties.
  static uint8_t last_theme = ui_theme_idx;
  if (ui_theme_idx != last_theme) {
    last_theme = ui_theme_idx;
    lv_subject_notify(&rtps_link_subject);
    // Same reason, different property: the theme switch restored the redundant
    // background fills, so take them out again.
    strip_all_overdraw();
    // The switch itself is the UI Settings Theme row (or a CALL FUNCTION
    // event reaching ui_events.cpp's theme_toggle, or the remote UI); this is
    // where firmware first sees the result, so it is saved from here, and the
    // row is brought into step with a switch it did not make.
    settings_set_theme(ui_theme_idx);
    lv_subject_set_int(&theme_subject, ui_theme_idx == UI_THEME_DAY ? 1 : 0);
  }
}

/////////////////////////////////////////////////////////////////////////////
// Backlight
//
// One brightness setting, 5..100 %, whoever changes it: the RTPS brightness
// command, the Tab5's side button, and the Brightness row of UI Settings.
// Saved a second after it stops changing, so a run
// of steps is one flash write rather than one per step.
/////////////////////////////////////////////////////////////////////////////

static constexpr uint32_t kBrightnessSaveDelayMs = 1000;
static lv_subject_t brightness_subject; // backlight %, kBrightnessMin..MaxPercent
static lv_timer_t *brightness_save_timer = nullptr;

static void brightness_save_cb(lv_timer_t *timer) {
  lv_timer_pause(timer);
  settings_set_brightness(lv_subject_get_int(&brightness_subject));
}

static void brightness_observer(lv_observer_t *, lv_subject_t *subject) {
  espp::M5StackTab5::get().brightness(static_cast<float>(lv_subject_get_int(subject)));
  if (brightness_save_timer != nullptr) { // null on the first run, at bind time
    lv_timer_reset(brightness_save_timer);
    lv_timer_resume(brightness_save_timer);
  }
}

// Any task. Clamped, so nothing can turn the screen fully off.
static void brightness_set(int percent) {
  std::lock_guard<std::recursive_mutex> lock(lvgl_mutex);
  lv_subject_set_int(&brightness_subject,
                     std::clamp(percent, kBrightnessMinPercent, kBrightnessMaxPercent));
}

// The Tab5's side button: the next of 25/50/75/100 % above the current level.
static void brightness_step() {
  std::lock_guard<std::recursive_mutex> lock(lvgl_mutex);
  const int32_t now = lv_subject_get_int(&brightness_subject);
  int32_t next = 25;
  for (int32_t level : {25, 50, 75, 100}) {
    if (level > now) {
      next = level;
      break;
    }
  }
  lv_subject_set_int(&brightness_subject, next);
}

/////////////////////////////////////////////////////////////////////////////
// TopBar clock
//
// The MIB sends Unix time plus its UTC offset in every MibStatus. It sets the
// system clock and the RTC, so the time keeps running through a lost link, and
// across a reboot without the MIB. Clock1 on every TopBar shows the system
// clock. No TZ is set, so the system clock simply holds the local wall time the
// MIB reported and nothing converts again.
/////////////////////////////////////////////////////////////////////////////

static constexpr uint32_t kClockPollMs = 1000;
static constexpr int64_t kClockMaxDriftS = 2; // disagree by more and the MCB wins
static std::atomic<bool> clock_valid{false};
static lv_subject_t clock_subject;
static char clock_buf[8];
static char clock_prev_buf[8];

// An RTC that lost power reads 2000; anything before 2025 is not a real time.
static bool clock_plausible(const std::tm &t) { return t.tm_year >= 125; }

// Any task.
static void clock_set(const std::tm &local) {
  std::tm copy = local;
  const timeval tv{.tv_sec = mktime(&copy), .tv_usec = 0};
  settimeofday(&tv, nullptr);
  clock_valid = true;
}

// RTPS receive task.
static void clock_note_mcb_time(const rammp::MibStatus &status) {
  if (status.epoch_s <= 0) {
    return; // 0: the MCB does not know the time
  }
  // epoch_s is UTC; the TopBar shows the wall clock where the chair is, so the
  // MIB's own offset comes off the wire with it. TZ is unset, which makes
  // localtime_r and mktime the identity, so the system clock holds local time.
  const time_t mcb =
      static_cast<time_t>(status.epoch_s + static_cast<int64_t>(status.utc_offset_min) * 60);
  std::tm t{};
  if (localtime_r(&mcb, &t) == nullptr || !clock_plausible(t)) {
    return;
  }
  if (clock_valid && std::llabs(static_cast<int64_t>(mcb - time(nullptr))) <= kClockMaxDriftS) {
    return;
  }
  clock_set(t);
  static espp::Logger clock_logger({.tag = "clock", .level = espp::Logger::Verbosity::INFO});
  if (espp::M5StackTab5::get().set_rtc_time(t)) {
    clock_logger.info("set from the MCB: {:%Y-%m-%d %H:%M:%S}", t);
  } else {
    clock_logger.warn("set from the MCB, but the RTC write failed");
  }
}

// LVGL task.
static void clock_poll_cb(lv_timer_t *) {
  char text[sizeof(clock_buf)] = "--:--";
  if (clock_valid) {
    const time_t now = time(nullptr);
    std::tm t{};
    gmtime_r(&now, &t);
    snprintf(text, sizeof(text), "%02d:%02d", t.tm_hour, t.tm_min);
  }
  if (strcmp(lv_subject_get_string(&clock_subject), text) != 0) {
    lv_subject_copy_string(&clock_subject, text);
  }
}

static void bind_clock_label(lv_obj_t *bar) {
  if (bar != nullptr) {
    lv_label_bind_text(ui_comp_get_child(bar, UI_COMP_TOPBAR_CLOCK), &clock_subject, nullptr);
  }
}

// One edge of the stick button, from the GPIO or from the remote UI channel --
// one path, so what a script presses is the real handling. Touches subjects,
// never widgets directly. Any task.
//
// "Select" -- the keypad's ENTER, which clicks whatever the joystick has
// focused -- fires on RELEASE, and only for a press shorter than
// kSelectMaxUs. The same button is held to stop driving and to start a
// calibration, and a select on the press edge would have clicked the focused
// control (on the Drive screen: opened the menu) at the start of every hold.
// kSelectMaxUs is a hold's grace period, so a press short enough to select
// never starts a hold filling, and one long enough to fill never selects.
static constexpr int64_t kSelectMaxUs = 500 * 1000; // == kBarGraceMs
static void stick_button_edge(bool active) {
  // lv_subject_set_int runs the observers synchronously on this task, and they
  // touch widgets, so this needs the LVGL lock
  std::lock_guard<std::recursive_mutex> lock(lvgl_mutex);

  // the panel follows every edge, so contact bounce can't strand it blue: the
  // last edge always wins
  lv_subject_set_int(&button_pressed_subject, active);
  // undebounced on purpose: the MCB wants the raw line state, and this is the
  // same every-edge signal the panel follows
  joy_button_pressed.store(active);

  const int64_t now = esp_timer_get_time();
  static int64_t pressed_at_us = 0;
  if (active) {
    pressed_at_us = now;
    button_takes_over = button_ends_mode();
    // ProtoBOB: the stick's top button is the brake whenever the brakes are off -- on the
    // press, not the release, and the press is spent on it (no select, no hold).
    if (protobob_on && lv_subject_get_int(&locked_subject) == 0) {
      protobob_brake(false);
      button_takes_over = true;
    }
    if (push_assist.load() && !drive_start_button.load()) {
      push_assist_refused_input.store(true); // the stick ends it, not the button
    }
  } else if (!button_takes_over && now - pressed_at_us < kSelectMaxUs) {
    select_key.store(true);
  }

  // only the counter is debounced. espp's GPIO glitch filters are ns-scale and
  // do nothing against millisecond-scale mechanical bounce.
  static int64_t last_press_us = 0;
  if (active && (now - last_press_us) > 30000) {
    last_press_us = now;
    lv_subject_set_int(&button_count_subject, lv_subject_get_int(&button_count_subject) + 1);
  }
}

// Runs on the Button's interrupt task (not in ISR context).
static void gpio48_button_callback(const espp::Interrupt::Event &event) {
  stick_button_edge(event.active);
}

static bool load_audio(size_t &out_size, size_t &out_sample_rate);
static void play_click(espp::M5StackTab5 &tab5);
// "Can't do that", heard (play_refusal) or heard and felt (refusal_feedback);
// defined with play_click. A warning or error sounds even with Sounds off.
static void play_refusal(bool warning = false);
static void refusal_feedback();

// DRV2605 haptic driver: brings the motor on the PCB's JST connector up and
// selects its effect library. The waveform slots are armed per play, by
// haptic_play().
static void init_haptic(espp::Logger &logger, espp::I2c &i2c);

// DA7280 haptic driver bring-up test (raw register read, no driver class yet)
static void test_da7280(espp::Logger &logger, espp::I2c &i2c,
                        const std::vector<uint8_t> &found_addresses);

// DA7280 driver functional test: exercises vibrate()/stop(), the
// acceleration/rapid-stop/frequency-tracking toggles, and a fault-status
// register peek, all with the Da7280 driver class (DRO mode).
static void test_da7280_functional(espp::Logger &logger, espp::I2c &i2c);

/////////////////////////////////////////////////////////////////////////////
// Push-and-hold gestures
//
// Three places in the HMI ask the user to hold an input for kHoldMs before
// something happens:
//
//   LockedScreen   stick forward   enters driving mode  -> DriveScreen
//                  (or the stick button: UI Settings "Start driving")
//   DriveScreen    stick button    leaves driving mode  -> LockedScreen
//   JoystickScreen stick button, or a finger on CALIBRATE: starts calibration
//
// An enable held on the stick used to leave the user holding it forward the
// moment the chair would take it, and the chair drove off at full speed (issue
// #11). The stick enable is back, but the stick now sends centred until it has
// been let go since the request (stick_wait_centre).
//
// Everything else that used to be a hold -- enter seat, enter actions, and the
// "pull the stick back to leave" exits on seat, bench, settings, actions,
// diagnostics and log -- is a burger-menu row now, one tap away from anywhere,
// so those gestures and the bars that showed their fill are gone.
//
// The DriveScreen is the odd one out because pulling the stick back is how you
// reverse: an exit on LV_KEY_DOWN there fired every time the user drove
// backwards, so it exits on the stick button instead.
//
// Each gesture's fill runs through a subject: the ring round the padlock and
// Calibrate's meter are bound to theirs, and the exit hold's has no widget.
//
// The lock state itself (locked_subject) is declared with the other subjects at
// the top of the file. Locked still leaves the menu reachable -- Log, UI
// Settings and the bench tools are useful with the chair not driving -- but
// nothing moves: the stick only drives from Drive (stick_drives).
/////////////////////////////////////////////////////////////////////////////

static constexpr uint32_t kHoldMs = 1000; // hold time to fill a gesture widget
// Dead time before a hold starts filling. The stick button doubles as select,
// and a select is a press shorter than this (kSelectMaxUs), so a tap never
// ticks a fill up and snaps it back.
static constexpr uint32_t kBarGraceMs = 500;
static constexpr int32_t kHoldMax = 100; // arc/bar range (LVGL's default)
// Beat between the unlock landing and the Drive screen dissolving in, so the
// unlocked padlock is legible rather than a flash.
static constexpr uint32_t kUnlockAdvanceMs = 1000;
// Poll cadence for the inputs. Matched to the ADC task's 33 ms period: joy_key
// cannot change faster than that, so a shorter period would only burn LVGL task
// time re-reading the same value.
static constexpr uint32_t kHoldPollMs = 33;

// Whether each input is currently released, and so free to start a new hold.
//
// This is the "let go first" rule, and it is per *input* rather than per
// gesture on purpose: completing one gesture usually navigates straight to a
// screen where another gesture watches the same input, and the user's thumb is
// still where it was. Without this, the button hold that enters driving would
// roll on into the Drive screen's exit hold, which watches the same button.
static bool joy_button_armed = true;
static bool joy_up_armed = true; // the stick held forward, the other way to drive

// progress and holding carry default member initializers rather than being
// spelled out at each definition below: the three gestures differ only in the
// four fields that follow, and -Wmissing-field-initializers is happy with a
// defaulted member but not with an omitted one.
struct HoldGesture {
  lv_subject_t progress{}; // 0..kHoldMax; the arc/bar is bound to this
  bool *armed;             // the input's "released since the last completion"
  bool (*is_held)();       // is the input held right now (sampled on LVGL task)
  bool (*applies)();       // is this gesture live on the current screen/page
  void (*completed)();     // what a full hold does
  uint32_t grace_ms = 0;   // dead time before the widget starts filling
  bool holding = false;    // edge detector for is_held && applies
};

static void hold_anim_exec_cb(void *var, int32_t value) {
  lv_subject_set_int(&static_cast<HoldGesture *>(var)->progress, value);
}

// Cancels any in-flight fill and empties the widget. The gesture doubles as the
// animation's `var`, so it is also the handle lv_anim_delete matches on.
static void hold_reset(HoldGesture *g) {
  lv_anim_delete(g, hold_anim_exec_cb);
  lv_subject_set_int(&g->progress, 0);
}

static void hold_anim_completed_cb(lv_anim_t *a) {
  auto *g = static_cast<HoldGesture *>(lv_anim_get_user_data(a));
  // Disarm before running the action: `completed` navigates, and the input is
  // still held at this instant, so whatever gesture watches that input on the
  // far side must not read the same unbroken hold as a fresh one.
  *g->armed = false;
  g->holding = false;
  // Deleting the animation from inside its own completed_cb (via hold_reset) is
  // safe and expected: lv_anim.c removes it from the list before calling us,
  // and anim_timer explicitly re-reads the list afterwards.
  hold_reset(g);
  // Confirmation feedback, the same for all three. Both calls are non-blocking
  // - one short I2C burst, and one xStreamBufferSend with a zero timeout - so
  // neither holds the LVGL task for the duration of the effect it starts.
  haptic_play(espp::Drv2605::Waveform::STRONG_CLICK, 1);
  play_click(espp::M5StackTab5::get());
  g->completed();
}

// Runs on the LVGL task rather than the ADC/button tasks that produce the
// inputs: everything here is LVGL state, and this way each animation is created
// and destroyed on the task that runs it.
static void hold_poll(HoldGesture *g) {
  const bool held = g->is_held();
  if (!held) {
    *g->armed = true;
  }
  const bool hold = held && *g->armed && g->applies();
  if (hold == g->holding) {
    return;
  }
  g->holding = hold;
  if (!hold) {
    hold_reset(g);
    return;
  }
  lv_anim_t a;
  lv_anim_init(&a);
  lv_anim_set_var(&a, g);
  lv_anim_set_user_data(&a, g);
  lv_anim_set_exec_cb(&a, hold_anim_exec_cb);
  lv_anim_set_values(&a, 0, kHoldMax);
  lv_anim_set_duration(&a, kHoldMs);
  // The delay holds act_time negative, so the exec callback does not run and the
  // widget stays empty until it elapses. Completion lands at grace + duration,
  // which is what a gesture with a grace period costs in total.
  lv_anim_set_delay(&a, g->grace_ms);
  lv_anim_set_completed_cb(&a, hold_anim_completed_cb);
  lv_anim_start(&a);
}

// The stick's own button. Reads the level the button callback mirrors out, not
// the edge-latched select_key: a hold gesture needs to know the button is still
// down, and select_key is consumed by the first indev read after the press.
static bool joy_button_held() { return joy_button_pressed.load() && !button_takes_over; }

// The stick held forward. joy_key is the Schmitt-triggered level the keypad reads,
// so the thresholds (Stick sensitivity) stay in one place, a diagonal resolves to
// one direction, and a push spent on ending AUTONOMOUS never shows here.
static bool joy_up_held() { return joy_key.load() == LV_KEY_UP; }

static bool drive_start_stick() {
  return lv_subject_get_int(&drive_start_subject) == kDriveStartStick;
}

// Whatever "Start driving" says asks to drive, held right now.
static bool drive_start_held() { return drive_start_stick() ? joy_up_held() : joy_button_held(); }

/////////////////////////////////////////////////////////////////////////////
// Lock / unlock, and the LockedScreen gesture
/////////////////////////////////////////////////////////////////////////////

// Locked means "not driving", and the Locked screen is where that changes.
// Holding the stick forward, or the stick button (UI Settings "Start driving";
// the legend under the padlock says which, and the spec's ACTIVATE DRIVE button
// is gone) asks the MIB to start driving, and nothing unlocks until the MIB says
// it has (activate_drive, lock_open). The ring round the padlock shows where
// that stands: it fills while the hold lasts, a
// quarter of it goes round while the MIB is asked, and it closes when the MIB
// answers. Then the spec's 01b frame -- the shackle rises, the band flips to
// ACTIVE -- held one second, and Drive dissolves in (Motion timing,
// "ACTIVATE DRIVE").
//
// Locking again is the MIB's call too: the chair stops, asked (the drive-exit
// hold) or not (a fault, the link), and drive_screen_follow_state brings the
// Locked screen back with the reason on its banner.

static constexpr int32_t kShackleRisePx = 30; // spec 01b: 103 px -> 133 px, bottom fixed
static constexpr uint32_t kRingSpinMs = 900;  // one turn of the waiting arc
static constexpr int32_t kRingWaitArc = 25;   // how much of the ring goes round
static constexpr uint32_t kUnlockDissolveMs = 280;

// One-shot, armed by the unlock and cancelled by a re-lock that beats it. Held
// so set_locked(true) can delete it: a re-lock inside the kUnlockAdvanceMs
// window would otherwise be immediately undone by the advance it left running.
static lv_timer_t *unlock_advance_timer = nullptr;

// Asked the MIB to drive, no answer yet: the ring is going round.
static bool lock_waiting = false;
// The shackle's resting geometry, read from the export at wiring time.
static int32_t shackle_rest_y = 0;
static int32_t shackle_rest_h = 0;

// The Drive screen, dissolving in one second after the unlock landed.
static void unlock_advance_cb(lv_timer_t *) {
  unlock_advance_timer = nullptr; // repeat_count 1: LVGL deletes it after this
  if (protobob_on) {
    protobob_open();
    return;
  }
  _ui_screen_change(&ui_DriveScreen, LV_SCREEN_LOAD_ANIM_FADE_ON, kUnlockDissolveMs, 0,
                    &ui_DriveScreen_screen_init);
}

static void ring_spin_cb(void *ring, int32_t angle) {
  lv_arc_set_rotation(static_cast<lv_obj_t *>(ring), angle);
}

// The ring and the padlock back at rest: empty, shackle down.
static void lock_visual_rest() {
  lock_waiting = false;
  lv_anim_delete(ui_LockRing, ring_spin_cb);
  lv_arc_set_rotation(ui_LockRing, 270);
  lv_arc_set_value(ui_LockRing, 0);
  lv_obj_set_y(ui_Shackle, shackle_rest_y);
  lv_obj_set_height(ui_Shackle, shackle_rest_h);
}

// Asked the MIB and waiting: a quarter of the ring goes round until it answers.
static void lock_visual_wait() {
  lock_waiting = true;
  lv_arc_set_value(ui_LockRing, kRingWaitArc);
  lv_anim_t a;
  lv_anim_init(&a);
  lv_anim_set_var(&a, ui_LockRing);
  lv_anim_set_exec_cb(&a, ring_spin_cb);
  lv_anim_set_values(&a, 270, 270 + 360);
  lv_anim_set_duration(&a, kRingSpinMs);
  lv_anim_set_repeat_count(&a, LV_ANIM_REPEAT_INFINITE);
  lv_anim_start(&a);
}

// While nothing else is showing, the ring follows the hold (stick or button:
// only the one "Start driving" picks ever fills).
static void lock_ring_hold_observer(lv_observer_t *, lv_subject_t *subject) {
  if (!lock_waiting && lv_subject_get_int(&locked_subject) != 0) {
    lv_arc_set_value(ui_LockRing, lv_subject_get_int(subject));
  }
}

// Locks or unlocks the HMI. Callers must hold lvgl_mutex: writing a subject runs
// its observers synchronously on the calling task and those touch widgets.
// Callers already on the LVGL task (timers, event callbacks) are covered by the
// lock lv_task_handler() is called under.
//
// Unlocking arms unlock_advance_cb, which opens Drive. Locking goes straight
// back to the Locked screen from wherever you were -- a hard cut, per the
// spec's rule that the move between LOCKED and ACTIVE is instant -- so a
// re-lock can never strand you on a screen that assumes the chair may move.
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

// Defined with the drive request it makes, further down.
static bool mcb_ready();
static bool drive_gate_ready(); // mcb_ready(), or in ProtoBOB protobob_ready()
static void activate_drive();
static void lock_open();

// The Locked screen's hold applies only while there is something to ask -- a
// MIB that is not ready gets the refusal once the push is a hold instead
// (entry_refusal_poll), rather than a ring that fills for a second and then
// says no.
static bool drive_gate_ready() { return protobob_on ? protobob_ready() : mcb_ready(); }
static bool unlock_applies() {
  return lv_subject_get_int(&locked_subject) != 0 && !lock_waiting &&
         lv_screen_active() == ui_LockedScreen && nav_menu_open == nullptr && drive_gate_ready();
}

// Holding the stick forward on the Locked screen: how driving is asked for by
// default. A flick past it is the stick walking focus, so it has the same grace
// as the button.
static HoldGesture unlock_stick_gesture{
    .armed = &joy_up_armed,
    .is_held = joy_up_held,
    .applies = [] { return drive_start_stick() && unlock_applies(); },
    .completed = [] { activate_drive(); },
    .grace_ms = kBarGraceMs,
};

// Or the stick button: the same hold that leaves driving on Drive (and so the
// same "let go first" flag).
static HoldGesture unlock_button_gesture{
    .armed = &joy_button_armed,
    .is_held = joy_button_held,
    .applies = [] { return !drive_start_stick() && unlock_applies(); },
    .completed = [] { activate_drive(); },
    // The button doubles as select (a tap opens the menu from the key), so a
    // tap must not tick the ring.
    .grace_ms = kBarGraceMs,
};

/////////////////////////////////////////////////////////////////////////////
// Moving between screens
//
// Spec V2 navigates with the burger menu: the key at the bottom of every
// screen opens a full-screen overlay of destinations, and DRIVE in the band
// goes home from anywhere. A screen change is just a screen change (see
// docs/ui-architecture.md).
//
// Swaps go through the SquareLine helper rather than lv_screen_load, so they
// take the same path as the boot screen's own transition and re-create the
// target if it was ever destroyed.
/////////////////////////////////////////////////////////////////////////////

// SettingsScreen, defined with its rows further down. The actuators
// page comes after the settings_spec.h pages.
static constexpr int32_t kActuatorsPage = SETTINGS_PAGE_COUNT;
static void setting_page_open(int32_t page);
static void settings_screen_ensure();
static void actions_screen_ensure();
static void actions_open();
static void diagnostics_screen_ensure();
static void diagnostics_open();

// Is the MCB currently telling us the chair is fit to drive, or to move the
// seat? Requires a live
// link as well as an OK state: if the status is stale we do not KNOW the state,
// and "unknown" is not "known good" on a device that moves someone. SHARED is
// driving from the Drive screen, with another node blending in.
static bool mcb_ready() {
  const auto state = static_cast<rammp::MibSystemState>(lv_subject_get_int(&mib_state_subject));
  return lv_subject_get_int(&estop_subject) == kEStopNone &&
         static_cast<RtpsLinkState>(lv_subject_get_int(&rtps_link_subject)) ==
             RtpsLinkState::CONNECTED &&
         (state == rammp::MibSystemState::IDLE || state == rammp::MibSystemState::ENABLED ||
          state == rammp::MibSystemState::SHARED);
}

// The MIB disables manual seat control while it is driving, so the seat screen asks for
// more than mcb_ready(): IDLE exactly. INITIALIZING and ERROR are barred by both.
static bool seat_ready() {
  return lv_subject_get_int(&estop_subject) == kEStopNone &&
         static_cast<RtpsLinkState>(lv_subject_get_int(&rtps_link_subject)) ==
             RtpsLinkState::CONNECTED &&
         static_cast<rammp::MibSystemState>(lv_subject_get_int(&mib_state_subject)) ==
             rammp::MibSystemState::IDLE;
}

// AUTONOMOUS or ESTOP, live: the MIB modes that stop the user driving and are not
// faults, so they get their own banner. Empty for anything else, or with the link down.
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

/////////////////////////////////////////////////////////////////////////////
// Saying why driving is not permitted
//
// One cause, several ErrorBanners. On the Locked screen, and on the screens a
// menu refusal can happen over: why a request to drive, or to open Seat
// Functions, was refused - the unlock hold is gated in applies(), so a refused
// one otherwise does nothing at all. On the DriveScreen and the SeatScreen: why
// it was cut short, by the link dropping or the MCB faulting. All word the
// cause from hmi_rtps_spec.hpp.
//
// entry_refused_subject records only THAT a request was refused. The banners work
// out WHY from the link and state subjects whenever any of them changes, so
// they always name the current cause - cable back in but no DHCP lease yet,
// say - rather than the one at the moment it first went wrong.
/////////////////////////////////////////////////////////////////////////////

static constexpr uint32_t kDriveRefusedShowMs = 3000; // how long one refusal stays up
static constexpr uint32_t kExitRefusedShowMs = 2000;  // a refused exit gets its own dwell
// Which push was refused, so the panel can say which.
enum : int32_t {
  kRefusedNone = 0,
  kRefusedDrive = 1, // a push barred before it was sent; the cause is read live
  kRefusedSeat = 2,
  // These three are the MIB's own doing, so they stay up for their whole window
  // rather than clearing the moment mcb_ready() comes back true - the chair being
  // fine again is exactly what makes them worth reading.
  kRefusedDriveNotGranted = 3, // asked to drive, never got ENABLED
  kRefusedDriveStopped = 4,    // was driving, the MIB stopped it
  kRefusedExit = 5,            // asked to stop, the MIB is still driving
  kRefusedDriveLost = 6,       // was driving, then the link went; cause read live
  // Drive picked from the menu while the MCB could not drive. Like kRefusedSeat:
  // no push holds it up, so it stays its window unless the cause clears.
  kRefusedDriveMenu = 7,
  // Asked for push assist (the Skunk Works tile), never got PUSH_ASSIST. The MIB's
  // own doing, like kRefusedDriveNotGranted.
  kRefusedPushAssist = 8,
};
static lv_subject_t entry_refused_subject; // kRefused*; panel up unless None
// Created paused and re-armed by each refusal, like haptic_label_timer, so a
// second push restarts the countdown rather than stacking a timer.
static lv_timer_t *entry_refused_timer = nullptr;

static_assert(sizeof(rammp::kHmiEthFailedText) <= rammp::kErrorTextLen &&
                  sizeof(rammp::kHmiLinkDownText) <= rammp::kErrorTextLen &&
                  sizeof(rammp::kHmiNoIpText) <= rammp::kErrorTextLen &&
                  sizeof(rammp::kHmiNoPeerText) <= rammp::kErrorTextLen,
              "refusal body outgrows the banner it shares with MCB faults");
static_assert(sizeof(rammp::kHmiEthFailedFooter) <= rammp::kErrorFooterLen &&
                  sizeof(rammp::kHmiLinkDownFooter) <= rammp::kErrorFooterLen &&
                  sizeof(rammp::kHmiNoIpFooter) <= rammp::kErrorFooterLen &&
                  sizeof(rammp::kHmiNoPeerFooter) <= rammp::kErrorFooterLen,
              "refusal footer outgrows the banner it shares with MCB faults");

struct RefusalText {
  const char *body;
  const char *footer;
};

static RefusalText link_refusal_text(RtpsLinkState link) {
  switch (link) {
  case RtpsLinkState::ETH_FAILED:
    return {rammp::kHmiEthFailedText, rammp::kHmiEthFailedFooter};
  case RtpsLinkState::LINK_DOWN:
    return {rammp::kHmiLinkDownText, rammp::kHmiLinkDownFooter};
  case RtpsLinkState::NO_IP:
    return {rammp::kHmiNoIpText, rammp::kHmiNoIpFooter};
  case RtpsLinkState::NO_PEER:
    return {rammp::kHmiNoPeerText, rammp::kHmiNoPeerFooter};
  case RtpsLinkState::CONNECTED:
    break;
  }
  return {"", ""}; // only asked when not CONNECTED
}

// Fills an ErrorBanner with why driving is not permitted right now. The
// titles are the caller's, because the same cause reads differently as a
// refused push and as a drive cut short; so is visibility.
static void fill_drive_blocked_panel(lv_obj_t *panel, const char *link_title,
                                     const char *mcb_title) {
  lv_obj_t *title = ui_comp_get_child(panel, UI_COMP_ERRORBANNER_BANNERTITLE);
  lv_obj_t *body = ui_comp_get_child(panel, UI_COMP_ERRORBANNER_BANNERBOX_BANNERMESSAGE);
  lv_obj_t *footer = ui_comp_get_child(panel, UI_COMP_ERRORBANNER_BANNERBOX_BANNERFOOTER);

  // The e-stop outranks everything, as in mcb_ready(): whatever else is wrong,
  // that is what stops the chair, and it needs the MIB to clear.
  if (const int32_t estop = lv_subject_get_int(&estop_subject); estop != kEStopNone) {
    const char *text = estop == kEStopLocal    ? rammp::kHmiEStopLocalText
                       : estop == kEStopRemote ? estop_remote_text
                       : estop == kEStopFault  ? rammp::kHmiEStopFaultText
                                               : rammp::kHmiEStopLinkText;
    lv_label_set_text(title,
                      estop == kEStopNoLink ? rammp::kHmiEStopLinkTitle : rammp::kHmiEStopTitle);
    lv_label_set_text(body, text);
    lv_label_set_text(footer, estop == kEStopFault    ? rammp::kHmiEStopFaultFooter
                              : estop == kEStopNoLink ? rammp::kHmiEStopLinkFooter
                                                      : rammp::kHmiEStopFooter);
    return;
  }

  // The link comes first, as in mcb_ready(): with no live link the state
  // subject is only the last thing the MCB said, not what it is saying now.
  const auto link = static_cast<RtpsLinkState>(lv_subject_get_int(&rtps_link_subject));
  if (link != RtpsLinkState::CONNECTED) {
    const RefusalText text = link_refusal_text(link);
    lv_label_set_text(title, link_title);
    lv_label_set_text(body, text.body);
    lv_label_set_text(footer, text.footer);
  } else {
    const auto state = static_cast<rammp::MibSystemState>(lv_subject_get_int(&mib_state_subject));
    const char *error_text = lv_subject_get_string(&error_text_subject);
    lv_label_set_text(title, mcb_title);
    if (error_text[0] != '\0') {
      lv_label_set_text(body, error_text);
    } else {
      lv_label_set_text_fmt(body, rammp::kHmiMcbNoTextFmt, static_cast<unsigned>(state),
                            rammp::to_string(state));
    }
    lv_label_set_text(footer, lv_subject_get_string(&error_footer_subject));
  }
}

// Fills a panel with a reason that is the MIB's own: its error_message when it sent
// one, and the given fallback when it did not. Used for the refusals that happen with
// the link up, where fill_drive_blocked_panel's "what is wrong with the link" half has
// nothing to say.
static void fill_mib_reason_panel(lv_obj_t *panel, const char *title, const char *fallback_body,
                                  const char *fallback_footer) {
  lv_obj_t *title_label = ui_comp_get_child(panel, UI_COMP_ERRORBANNER_BANNERTITLE);
  lv_obj_t *body = ui_comp_get_child(panel, UI_COMP_ERRORBANNER_BANNERBOX_BANNERMESSAGE);
  lv_obj_t *footer = ui_comp_get_child(panel, UI_COMP_ERRORBANNER_BANNERBOX_BANNERFOOTER);
  const char *error_text = lv_subject_get_string(&error_text_subject);
  const char *error_footer = lv_subject_get_string(&error_footer_subject);

  lv_label_set_text(title_label, title);
  lv_label_set_text(body, error_text[0] != '\0' ? error_text : fallback_body);
  lv_label_set_text(footer, error_footer[0] != '\0' ? error_footer : fallback_footer);
}

// Fills a panel with the MIB mode in force (mib_mode), if any. Returns whether
// there was one, so the caller shows the panel.
static bool fill_mib_mode_panel(lv_obj_t *panel) {
  const auto mode = mib_mode();
  if (!mode) {
    return false;
  }
  // While the latch's own messages arrive they are the e-stop's word: estop_subject has
  // already shown it, and cleared it on release. MibStatus is slower (2 Hz), so for up to
  // 500 ms after a release it still says ESTOP; without this, its banner flashes up just
  // as the stop clears. With no e-stop messages, MibStatus is all there is, so it shows.
  if (*mode == rammp::MibSystemState::ESTOP &&
      lv_subject_get_int(&estop_latch_fresh_subject) != 0) {
    return false;
  }
  switch (*mode) {
  case rammp::MibSystemState::ESTOP:
    fill_mib_reason_panel(panel, rammp::kHmiEStopTitle, rammp::kHmiMibEStopText,
                          rammp::kHmiEStopFooter);
    break;
  case rammp::MibSystemState::PUSH_ASSIST:
    // The footer names what ends it, which is whatever "Start driving" picks.
    fill_mib_reason_panel(panel, rammp::kHmiPushAssistTitle, rammp::kHmiPushAssistText,
                          drive_start_stick() ? rammp::kHmiPushAssistStickFooter
                                              : rammp::kHmiPushAssistButtonFooter);
    break;
  default:
    fill_mib_reason_panel(panel, rammp::kHmiAutonomousTitle, rammp::kHmiAutonomousText,
                          rammp::kHmiAutonomousFooter);
    break;
  }
  return true;
}

// Binds `cb` on `panel` to every subject the cause depends on, so the subject
// argument each observer gets is ignored: whichever fired, the answer depends
// on all of them.
static void bind_to_drive_blocked_cause(lv_obj_t *panel, lv_observer_cb_t cb) {
  keep_overlay_fill(panel);
  for (lv_subject_t *subject : {&estop_subject, &estop_latch_fresh_subject, &rtps_link_subject,
                                &mib_state_subject, &error_text_subject, &error_footer_subject}) {
    lv_subject_add_observer_obj(subject, cb, panel, nullptr);
  }
}

// Shows or hides a banner, sounding the refusal when one comes up on the
// screen in front: a warning or an error arriving is heard as well as read.
// Only on the rise, because every cause subject re-runs the observers.
static void banner_show(lv_obj_t *panel, bool up) {
  const bool was_up = !lv_obj_is_hidden(panel);
  lv_obj_set_hidden(panel, !up);
  if (up && !was_up && lv_obj_get_screen(panel) == lv_screen_active()) {
    play_refusal(true);
  }
}

// Locked, and the screens a menu refusal lands on. Says which request was
// refused, and hides itself the moment
// the MCB is ready again, so it never claims a fault that has already cleared.
static void entry_refused_panel_observer(lv_observer_t *observer, lv_subject_t *) {
  lv_obj_t *panel = lv_observer_get_target_obj(observer);
  // Every show and hide goes through here. On the Locked screen the banner
  // takes the top of the body, which is where the padlock is, and half a
  // padlock under a fault reads as a drawing glitch -- so the padlock and its
  // ring step aside while the banner is up.
  auto shown = [panel](bool up) {
    banner_show(panel, up);
    if (panel == ui_ErrorBanner2) {
      for (lv_obj_t *art : {ui_LockRing, ui_Shackle, ui_LockBody, ui_LockKeyhole}) {
        lv_obj_set_hidden(art, up);
      }
      // Nothing drives from the push assist screen, so it does not say how to.
      lv_obj_set_hidden(ui_DriveHint, up && mib_mode() == rammp::MibSystemState::PUSH_ASSIST);
    }
  };
  // An engaged e-stop is up for as long as it holds, asked or not: it is the one
  // warning that must never wait for a push to be seen.
  if (lv_subject_get_int(&estop_subject) != kEStopNone) {
    fill_drive_blocked_panel(panel, rammp::kHmiLinkRefusedTitle, rammp::kHmiMcbRefusedTitle);
    shown(true);
    return;
  }
  // The MIB's own modes, the same way: up while the MIB reports them, and they
  // say why any refusal behind them happened.
  if (fill_mib_mode_panel(panel)) {
    shown(true);
    return;
  }
  const int32_t refused = lv_subject_get_int(&entry_refused_subject);
  if (refused == kRefusedNone || refused == kRefusedExit) {
    // kRefusedExit belongs to the DriveScreen's own panel, not this one.
    shown(false);
    return;
  }
  // The MIB's own refusals: shown for their window whatever the state says now,
  // because "driving stopped" is worth reading precisely when all is well again.
  if (refused == kRefusedDriveNotGranted || refused == kRefusedDriveStopped) {
    const bool stopped = refused == kRefusedDriveStopped;
    // "Again" means whichever hold "Start driving" picks.
    const char *const stopped_footer =
        drive_start_stick() ? rammp::kHmiDriveStoppedPushFooter : rammp::kHmiDriveStoppedFooter;
    fill_mib_reason_panel(panel,
                          stopped ? rammp::kHmiDriveStoppedTitle : rammp::kHmiDriveNotGrantedTitle,
                          stopped ? rammp::kHmiDriveStoppedText : rammp::kHmiDriveNotGrantedText,
                          stopped ? stopped_footer : rammp::kHmiDriveNotGrantedFooter);
    shown(true);
    return;
  }
  if (refused == kRefusedPushAssist) {
    fill_mib_reason_panel(panel, rammp::kHmiPushAssistRefusedTitle,
                          rammp::kHmiPushAssistRefusedText, rammp::kHmiDriveNotGrantedFooter);
    shown(true);
    return;
  }
  if (mcb_ready()) {
    shown(false);
    return;
  }
  if (refused == kRefusedSeat) {
    fill_drive_blocked_panel(panel, rammp::kHmiSeatLinkRefusedTitle,
                             rammp::kHmiSeatMcbRefusedTitle);
  } else if (refused == kRefusedDriveLost) {
    fill_drive_blocked_panel(panel, rammp::kHmiDriveLostLinkTitle, rammp::kHmiDriveLostMcbTitle);
  } else {
    fill_drive_blocked_panel(panel, rammp::kHmiLinkRefusedTitle, rammp::kHmiMcbRefusedTitle);
  }
  shown(true);
}

static void bind_entry_refused_panel(lv_obj_t *panel) {
  keep_overlay_fill(panel);
  if (panel == nullptr) {
    return;
  }
  lv_subject_add_observer_obj(&entry_refused_subject, entry_refused_panel_observer, panel, nullptr);
  bind_to_drive_blocked_cause(panel, entry_refused_panel_observer);
}

// DriveScreen and SeatScreen. No push to wait for here: entry already required a live
// link and an OK state, so anything else means it was lost mid-drive. The banner stays up for as
// long as that lasts rather than timing out, and clears by itself when the link and state recover.
// A state neither board knows counts as not OK (mcb_ready compares against OK), so it raises the
// banner rather than silently hiding it.
static void drive_screen_warning_observer(lv_observer_t *observer, lv_subject_t *) {
  lv_obj_t *panel = lv_observer_get_target_obj(observer);
  // The e-stop before a refused exit: it is the reason the chair is stopping.
  if (lv_subject_get_int(&estop_subject) != kEStopNone) {
    fill_drive_blocked_panel(panel, rammp::kHmiLinkLostTitle, rammp::kHmiMcbFaultTitle);
    banner_show(panel, true);
    return;
  }
  // A MIB mode is not a fault: say which, for the moment before Locked takes over.
  if (fill_mib_mode_panel(panel)) {
    banner_show(panel, true);
    return;
  }
  // A refused exit: the MIB is still driving, so the screen stays and says why.
  if (lv_subject_get_int(&entry_refused_subject) == kRefusedExit &&
      lv_screen_active() == ui_DriveScreen) {
    fill_mib_reason_panel(panel, rammp::kHmiExitRefusedTitle, rammp::kHmiExitRefusedText,
                          rammp::kHmiExitRefusedFooter);
    banner_show(panel, true);
    return;
  }
  if (mcb_ready()) {
    banner_show(panel, false);
    return;
  }
  fill_drive_blocked_panel(panel, rammp::kHmiLinkLostTitle, rammp::kHmiMcbFaultTitle);
  banner_show(panel, true);
}

static void bind_mcb_lost_panel(lv_obj_t *panel) {
  keep_overlay_fill(panel);
  if (panel == nullptr) {
    return;
  }
  // Also on the refusal subject: a refused exit is raised with the link and state
  // unchanged, so nothing else would bring this panel back.
  lv_subject_add_observer_obj(&entry_refused_subject, drive_screen_warning_observer, panel,
                              nullptr);
  bind_to_drive_blocked_cause(panel, drive_screen_warning_observer);
}

static void entry_refused_clear() {
  lv_timer_pause(entry_refused_timer);
  lv_subject_set_int(&entry_refused_subject, 0);
}

static void entry_refused_timer_cb(lv_timer_t *) { entry_refused_clear(); }

// Defined below, with the drive gestures that raise most of these.
static void entry_refused_show(int32_t which, uint32_t show_ms);

// Runs from hold_poll_cb, on the same input and cadence as the gesture it
// shadows.
static void entry_refusal_poll() {
  // Holding the stick forward (or the button, per "Start driving") on the Locked
  // screen is the unlock gesture, so a hold there with the MCB not ready is a
  // refused attempt to drive. A hold, not a press: under kBarGraceMs the button
  // is a tap, which only selects, and the stick a flick, which only moves focus.
  // Once per press, timed here rather than read off the armed flags, which the
  // gestures own and which cannot tell a fresh press from a held one.
  static int64_t pressed_at_us = 0;
  static bool refused_this_press = false;
  const int64_t now = esp_timer_get_time();
  if (!drive_start_held()) {
    pressed_at_us = 0;
    refused_this_press = false;
  } else if (pressed_at_us == 0) {
    pressed_at_us = now;
  }
  const bool pushed = pressed_at_us != 0 && !refused_this_press &&
                      now - pressed_at_us >= static_cast<int64_t>(kBarGraceMs) * 1000;

  const bool attempt = lv_screen_active() == ui_LockedScreen && nav_menu_open == nullptr &&
                       lv_subject_get_int(&locked_subject) != 0;
  const int32_t page = attempt ? kRefusedDrive : kRefusedNone;
  const int32_t refused = lv_subject_get_int(&entry_refused_subject);
  if (pushed && page != kRefusedNone && !drive_gate_ready()) {
    // Through the helper, so this always gets its own dwell back after a refusal
    // that asked for a shorter one.
    refused_this_press = true;
    entry_refused_show(page, kDriveRefusedShowMs);
    // Distinct from the STRONG_CLICK a completed hold gives, so a refusal can
    // be felt as well as read.
    refusal_feedback();
  } else if ((refused == kRefusedDrive && (refused != page || drive_gate_ready())) ||
             ((refused == kRefusedSeat || refused == kRefusedDriveLost ||
               refused == kRefusedDriveMenu) &&
              mcb_ready())) {
    // A refused drive is tied to the push on the Locked screen, so it goes
    // with it. A refused seat comes from the menu -- no push to hold it up --
    // so it stays its window (entry_refused_timer) unless the cause clears.
    // Clear rather than merely hide, so a cause that clears and then recurs
    // inside the window does not bring the panel back without a new push.
    entry_refused_clear();
  }
}

// The MIB decides whether the chair drives: the joystick asks with a DriveCommand and
// shows the DriveScreen only once MibStatus says ENABLED. Two windows, because saying
// "that was refused" and giving up on the request are different jobs:
//
//  - kDriveAnswerUs is when to speak. One MibStatus period plus a margin, so a sample
//    already in flight when the request went out cannot be mistaken for a refusal.
//    This is as early as a refusal can honestly be known, and waiting longer just
//    reads as the HMI ignoring the user.
//  - kDriveWaitUs is when to stop asking, so a silent MIB is not left with a live
//    request. The warning is long since up by then.
static constexpr int64_t kDriveAnswerUs =
    std::chrono::duration_cast<std::chrono::microseconds>(rammp::kMibStatusPeriod +
                                                          std::chrono::milliseconds{250})
        .count();
static constexpr int64_t kDriveWaitUs =
    std::chrono::duration_cast<std::chrono::microseconds>(rammp::kMibStatusTimeout).count();
static std::atomic<rammp::DriveRequest> drive_request{rammp::DriveRequest::DISABLE};
static int64_t drive_wait_until_us; // 0 = not waiting for an answer
static int64_t drive_wait_warn_us;  // 0 = nothing left to say about that request
// Leaving is a request too: the MIB decides when driving stops, so the exit gesture
// asks and this is how long to wait before telling the user it was refused.
static int64_t drive_exit_until_us; // 0 = not waiting for the MIB to stop
// Latched separately from the deadline: a refused exit clears the deadline when it
// raises its warning, and the MIB granting the stop late must still read as the user
// leaving rather than as the chair stopping on its own.
static bool drive_exit_requested;
// The stop was asked by the burger key, not the exit hold: once the MIB grants
// it, the menu opens over the Locked screen, which is what the key was for.
static bool drive_exit_then_menu;

static void drive_publish() {
  rtps_comms_publish_drive(drive_request.load(), drive_profile_published.load(), false);
}

static void drive_ask(rammp::DriveRequest request) {
  drive_request.store(request);
  drive_publish();
}

// Both refusals read the same: see entry_refusal_poll. The dwell is the caller's,
// because a refused exit is asked to stay up for less time than a refused entry, and
// the timer is shared - so the period has to be set on every raise, not once.
static void entry_refused_show(int32_t which, uint32_t show_ms) {
  lv_subject_set_int(&entry_refused_subject, which);
  lv_timer_set_period(entry_refused_timer, show_ms);
  lv_timer_reset(entry_refused_timer);
  lv_timer_resume(entry_refused_timer);
}

// Push assist rides DriveCommand as push_assist on a DISABLE (rammp-rtps#18: a DISABLE
// with it set asks for PUSH_ASSIST, one without asks for IDLE). Neither request is kept
// in drive_request, so each goes out on its own. A re-sent drive_request (a profile
// tap, drive_wait_poll's timeout) would be a plain DISABLE and would end push assist;
// what keeps that from happening is the screen, not the protocol: in PUSH_ASSIST the
// HMI sits on the Locked screen's banner (drive_screen_follow_state), where neither
// path can be reached. The e-stop's DISABLE ending push assist is wanted.
//
// Entering: the Skunk Works tile asks, then waits like drive_request_enter does,
// and the Locked screen says "PUSH ASSIST REFUSED" if the MIB never enters it.
static int64_t push_assist_wait_until_us; // 0 = not waiting for an answer

static void push_assist_ask() {
  rtps_comms_publish_drive(rammp::DriveRequest::DISABLE, drive_profile_published.load(), true);
  push_assist_wait_until_us = esp_timer_get_time() + kDriveAnswerUs;
}

// Leaving: the "Start driving" input while in PUSH_ASSIST (the ADC task watches it),
// or the burger key, as on the Drive screen. Sent again every kPushAssistExitResendUs
// for as long as the input lasts, since the MIB answers only with its next status and
// the link is best-effort. The contract allows this (rammp-rtps#18): a request may be
// repeated until MibStatus answers it, and this one stops the moment the MIB has left.
// push_assist_poll sounds the refusal if the MIB is still in push assist
// kDriveAnswerUs after the first request it has not answered. Any task.
static constexpr int64_t kPushAssistExitResendUs = 500 * 1000;
static std::atomic<int64_t> push_assist_exit_sent_us{0};
static std::atomic<int64_t> push_assist_exit_since_us{0}; // 0 = nothing unanswered
// The burger key asked: once the MIB has left, the menu opens over the Locked
// screen, which is what the key was for. LVGL task.
static bool push_assist_exit_then_menu = false;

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

// The burger key on the push assist screen. LVGL task.
static void push_assist_exit_then_open_menu() {
  push_assist_exit_then_menu = true;
  push_assist_exit_sent_us.store(0); // a key press is always sent
  push_assist_exit();
}

// The DriveScreen is a view of one fact: the MIB is driving. It opens whenever
// MibStatus says ENABLED or SHARED and closes as soon as it stops saying so, whoever asked --
// this firmware's own DriveCommand is only how it asks the MIB to get there, and the
// MIB can enter or leave driving without being asked. Anything else lets the screen
// disagree with the chair, which is the one thing it must never do.
//
// Closing wants a live link as well as a state: with the link down the last state is
// not news, so the screen stays up and drive_screen_warning_observer says the link is
// gone. Tipping someone off the driving screen on a blip is worse than the banner.
static void drive_screen_follow_state() {
  if (protobob_on) {
    protobob_follow_state(); // the brakes decide there, not driving
    return;
  }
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

// Asking the MIB to start driving: the stick forward or its button held on the
// Locked screen (unlock_stick_gesture / unlock_button_gesture, through
// activate_drive).
//
// Ask, then wait: drive_screen_follow_state opens the screen when the MIB says
// it is driving, and the deadline is only how long to wait before giving up.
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

// The unlock hold completed. Refused on the spot when the MIB
// could not act on it; otherwise asked, with the ring going round until the MIB
// answers (drive_screen_follow_state opens the lock on ENABLED, and stops the
// ring if the answer window passes without one).
static void activate_drive() {
  if (lv_subject_get_int(&locked_subject) == 0 || lock_waiting) {
    return; // already driving, or already asked
  }
  if (protobob_on) {
    protobob_release(); // ProtoBOB: the hold releases the brakes; ENABLE is a button
    return;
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

// The MIB said ENABLED: spec 01b, a hard cut. The ring closes, the shackle rises
// kShackleRisePx with its bottom edge where it was, and
// set_locked(false) flips the band to ACTIVE and starts the one-second hold
// before Drive dissolves in.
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

// Asks the MIB to stop driving: the exit hold below, or the burger key on the
// Drive screen (then_menu), which may open the menu only once driving has
// stopped. drive_screen_follow_state leaves the screen when the MIB does stop;
// drive_wait_poll says so if it does not.
static void drive_exit_ask(bool then_menu) {
  drive_ask(rammp::DriveRequest::DISABLE);
  drive_exit_requested = true;
  drive_exit_then_menu = then_menu;
  drive_exit_until_us = esp_timer_get_time() + kDriveAnswerUs;
}

// Exits on the stick BUTTON, not on pulling the stick back: pulling back is how
// you drive in reverse, so a pull-to-exit gesture fired every time the user
// reversed. The button is the only input on this screen that means nothing to
// driving.
//
// This one survives the move to the burger menu because it is not navigation:
// it asks the MIB to stop. Leaving the screen by any other route does not.
static HoldGesture drive_exit_gesture{
    .armed = &joy_button_armed,
    .is_held = joy_button_held,
    .applies = [] { return lv_screen_active() == ui_DriveScreen && nav_menu_open == nullptr; },
    // Ask only. drive_screen_follow_state closes the screen once the MIB actually
    // stops driving, so a MIB that does not stop cannot leave someone looking at the
    // main screen while the chair is still moving.
    .completed = [] { drive_exit_ask(false); },
    // The button doubles as select, so a tap would visibly tick the bar and
    // snap back without this.
    .grace_ms = kBarGraceMs,
};

// Which page of the seat screen is showing: 0 = the function buttons, 1 = the
// adjustment panel over them (spec 04b).
static int seat_page = 0;

// Defined with the rest of the seat navigation below, which is where the button
// grid it restores focus into is declared.
static void seat_show_buttons_page();

// Seat and Swivel on the seat screen: SeatControlScreen. Defined with
// the screens built on demand.
static void seat_control_open(SeatStick target);
// Coming back from SeatControlScreen, the seat screen's cursor goes back to the
// button that opened it rather than to the top. Set just before the change.
static bool seat_control_returning = false;

// Calibrate is press-and-HOLD, never a tap: a run takes the stick over for the
// best part of a minute, so it should not start from a brush of the screen or
// a stray click of the stick button. Holding the Calibrate button, or the stick
// button anywhere on the joystick screen, fills the meter along the bottom of
// the button (bound in app_main) and starts a run when it is full; the same
// hold during a run cancels it.
//
// The touch half is polled -- "is a pointer down, and on Calibrate?" at the
// gesture's own cadence -- rather than tracked from the button's press events,
// so there is no event to miss and nothing to keep in step. Both inputs feed
// the one gesture and share its grace and fill time.
static bool calibrate_touch_held() {
  if (ui_CalibrateButton == nullptr || lv_screen_active() != ui_JoystickScreen) {
    return false;
  }
  for (lv_indev_t *indev = lv_indev_get_next(nullptr); indev != nullptr;
       indev = lv_indev_get_next(indev)) {
    if (lv_indev_get_type(indev) != LV_INDEV_TYPE_POINTER ||
        lv_indev_get_state(indev) != LV_INDEV_STATE_PRESSED) {
      continue;
    }
    lv_point_t point;
    lv_indev_get_point(indev, &point);
    if (lv_indev_search_obj(lv_screen_active(), &point) == ui_CalibrateButton) {
      return true;
    }
  }
  return false;
}
static bool calibrate_held() { return joy_button_held() || calibrate_touch_held(); }

// Its own "let go first" flag, not joy_button_armed: that one is shared with
// drive_exit_gesture, whose poll sees the stick button up while a FINGER holds
// Calibrate and re-arms it every 33 ms -- so a completed touch hold was armed
// again at once, and one long press started a run and then cancelled it.
static bool calibrate_armed = true;

static HoldGesture calibrate_gesture{
    .armed = &calibrate_armed,
    .is_held = calibrate_held,
    .applies = [] { return lv_screen_active() == ui_JoystickScreen && nav_menu_open == nullptr; },
    .completed = [] { joystick_cal_toggle(); },
    // The button doubles as select, so a tap must not tick the fill.
    .grace_ms = kBarGraceMs,
};

// Three gestures, the first in two flavours. Everything else that used to be one
// -- enter the drive, seat and actions screens, leave the seat, bench, settings,
// actions, diagnostics and log screens -- is a menu row or the DRIVE cell now.
static HoldGesture *const kHoldGestures[] = {
    &unlock_stick_gesture,
    &unlock_button_gesture,
    &drive_exit_gesture,
    &calibrate_gesture,
};

static void hold_poll_cb(lv_timer_t *) {
  // The self-test overlay owns the stick while it is up (see the keypad read in
  // app_main). Cancel anything mid-fill rather than let it complete - and
  // navigate - behind the overlay.
  if (selftest_ui_visible()) {
    for (HoldGesture *g : kHoldGestures) {
      if (g->holding) {
        g->holding = false;
        hold_reset(g);
      }
    }
    return;
  }
  entry_refusal_poll();
  for (HoldGesture *g : kHoldGestures) {
    hold_poll(g);
  }
}

/////////////////////////////////////////////////////////////////////////////
// SeatScreen: joystick navigation of both pages
//
// The joystick walks each page as the grid the user sees rather than as the
// flat list LVGL's own focus_next would give. Each page has its own group and
// its own cursor:
//
//   function buttons                adjustment page (spec 04b)
//   [ FB Tilt   ] [ Side Tilt   ]   [ < ]
//   [ Elevation ] [ Translation ]   [     -     ] [     +     ]
//   [ Static    ] [ Dynamic     ]   [ 0deg ] [ 15deg ] [ 25deg ]
//
// The rows are different lengths, which is why a grid carries a per-row count
// rather than one column total. The ButtonGrid also serves the bench gate's
// PIN pad.
//
// Picking one of the four function buttons names its motion on the adjustment
// page and shows it over the buttons; "<", or left from the first column,
// hides it again. The page's buttons step the motion or send it to a preset.
/////////////////////////////////////////////////////////////////////////////

static constexpr int kGridMaxRows = 4; // the PIN pad's bottom row is the fourth
static constexpr int kGridMaxCols = 3;

// A page's focusable buttons in visual order, plus where the cursor is. Cells
// are filled in at wiring time: the ui_* globals are null until ui_init runs.
// A cell may be null where the layout has a hole -- the PIN pad's bottom row
// starts at the middle column -- and the cursor steps over those.
struct ButtonGrid {
  lv_obj_t *cell[kGridMaxRows][kGridMaxCols];
  int cols[kGridMaxRows]; // buttons in each row; rows may differ in length
  int rows;
  int row; // cursor
  int col;
};

static ButtonGrid seat_buttons_grid;
static ButtonGrid seat_adjust_grid;

// Which seat function the SeatAdjustmentPanel is showing. A subject rather than
// an lv_label_set_text from the click handler, so the label is reached the same
// way as every other piece of UI state (see CLAUDE.md). Buffers are static for
// the same reason the subject is — the subject stores its copy in them, and both
// have to outlive the label bound to them.
static char seat_function_buf[24];
static char seat_function_prev_buf[24];
static_assert(sizeof(seat_function_buf) > sizeof("Elevation"), "label buffer too small");
static lv_subject_t seat_function_subject;

// Which seat axis each function button adjusts. The buttons take the rows of
// RAMMP_SEAT_AXIS_TABLE in order, so adding a row to the table is all it takes
// to give the next button a job; -1 is a button with no row behind it, which
// today is the Static/Dynamic pair on the third row.
static constexpr int seat_button_axis(int row, int col) {
  const int index = row * 2 + col;
  return row < 2 && index < static_cast<int>(rammp::kSeatAxisCount) ? index : -1;
}
// The axis the adjustment page is showing; -1 until a function button is pressed.
static int seat_selected_axis = -1;

// All three defined with the settings rows further down, which own the seat
// values and the path that asks the MCB to move one.
static void seat_step(size_t row, int direction);
static void seat_request(rammp::SeatAxis axis, int32_t target);
static void seat_angle_refresh();

// Arrow keys arrive here as LV_EVENT_KEY on the focused button: lv_indev only
// consumes NEXT/PREV/ENTER/ESC itself and passes everything else through
// lv_group_send_data. That is what lets a grid do its own 2D movement.
//
// user_data is the grid the button belongs to, so one callback serves both
// pages. Leaving the screen is a menu row now, so LV_KEY_LEFT only moves the
// cursor.
static void grid_key_cb(lv_event_t *e) {
  auto *g = static_cast<ButtonGrid *>(lv_event_get_user_data(e));
  // The cursor is whichever cell holds focus, not wherever it was last left:
  // coming back up from the burger key, the group put focus on a cell without
  // telling the grid.
  const lv_obj_t *here = lv_event_get_target_obj(e);
  for (int r = 0; r < g->rows; r++) {
    for (int c = 0; c < g->cols[r]; c++) {
      if (g->cell[r][c] == here) {
        g->row = r;
        g->col = c;
      }
    }
  }
  switch (lv_event_get_key(e)) {
  case LV_KEY_UP:
    g->row--;
    break;
  case LV_KEY_DOWN:
    if (g->row + 1 >= g->rows) {
      nav_to_key(); // below the bottom row is the burger key
      return;
    }
    g->row++;
    break;
  case LV_KEY_LEFT:
    // Left off the adjustment page's left edge is "back", as "<" is.
    if (g == &seat_adjust_grid && g->col == 0) {
      seat_show_buttons_page();
      return;
    }
    g->col--;
    break;
  case LV_KEY_RIGHT:
    g->col++;
    break;
  default:
    return;
  }
  // Clamp rather than wrap. On a control surface you steer by feel, and running
  // off one edge to reappear at the opposite one is disorienting. The column is
  // re-clamped after a row change too, since rows can be different lengths.
  g->row = std::clamp(g->row, 0, g->rows - 1);
  g->col = std::clamp(g->col, 0, g->cols[g->row] - 1);
  // Step over a hole in the row, outward first and then back, so the cursor
  // lands on the nearest real button whichever edge it came from.
  while (g->cell[g->row][g->col] == nullptr && g->col < g->cols[g->row] - 1) {
    g->col++;
  }
  while (g->cell[g->row][g->col] == nullptr && g->col > 0) {
    g->col--;
  }
  if (g->cell[g->row][g->col] != nullptr) {
    lv_group_focus_obj(g->cell[g->row][g->col]);
  }
}

// Puts the cursor on `button`, so joystick movement carries on from wherever a
// finger last landed instead of from where the joystick left off.
static void grid_sync_cursor(ButtonGrid *g, lv_obj_t *button) {
  for (int r = 0; r < g->rows; r++) {
    for (int c = 0; c < g->cols[r]; c++) {
      if (g->cell[r][c] != nullptr && g->cell[r][c] == button) {
        g->row = r;
        g->col = c;
      }
    }
  }
  lv_group_focus_obj(button);
}

// A press on the adjustment page. "-" and "+" move the selected axis one step
// from where the MCB last said it is; the three presets send the angle written
// on their own label. Every one of them is an absolute target, so a preset and a
// step are the same message and a lost one cannot leave the seat drifting.
//
// The preset reads its number off the label rather than from a table here, so
// relabelling the button in SquareLine changes what it asks for with nothing in
// the firmware to keep in step. The number is in the axis' display units - "15"
// on a one-decimal axis is 15.0 degrees, raw 150.
static int32_t seat_preset_target(size_t row, const lv_obj_t *label) {
  const rammp::SeatAxisSpec &spec = rammp::kSeatAxes[row];
  const char *text = lv_label_get_text(label);
  int32_t whole = 0;
  const bool negative = text != nullptr && *text == '-';
  for (const char *c = negative ? text + 1 : text; c != nullptr && *c >= '0' && *c <= '9'; c++) {
    whole = whole * 10 + (*c - '0');
  }
  for (uint8_t i = 0; i < spec.decimals; i++) {
    whole *= 10;
  }
  return negative ? -whole : whole;
}

// Takes focus, then acts. Nothing happens before a function button has picked an
// axis: the page can only be reached through one, but the cursor is not proof of
// that on its own.
static void grid_click_cb(lv_event_t *e) {
  auto *button = lv_event_get_target_obj(e);
  grid_sync_cursor(static_cast<ButtonGrid *>(lv_event_get_user_data(e)), button);
  if (seat_selected_axis < 0) {
    return;
  }
  const auto row = static_cast<size_t>(seat_selected_axis);
  if (button == ui_SeatAdjustmentButton1 || button == ui_SeatAdjustmentButton2) {
    seat_step(row, button == ui_SeatAdjustmentButton1 ? -1 : +1);
    return;
  }
  // Named rather than reached with lv_obj_get_child: each button holds a
  // container, and the label is inside that.
  const lv_obj_t *label = button == ui_SeatAdjustmentButton3   ? ui_SeatAdjustmentButtonLabel3
                          : button == ui_SeatAdjustmentButton4 ? ui_SeatAdjustmentButtonLabel4
                          : button == ui_SeatAdjustmentButton5 ? ui_SeatAdjustmentButtonLabel5
                                                               : nullptr;
  if (label == nullptr) {
    return; // a preset button the export no longer has
  }
  seat_request(rammp::kSeatAxes[row].id, seat_preset_target(row, label));
}

// Both a tap and the joystick button land here: with seat_group owning the
// indev, LVGL raises LV_EVENT_CLICKED on the focused button for an ENTER key
// exactly as it does for a touch release.
//
// user_data is the button's own label for the four live buttons and null for the
// inert pair, so those only take focus.
static void seat_click_cb(lv_event_t *e) {
  lv_obj_t *button = lv_event_get_target_obj(e);
  grid_sync_cursor(&seat_buttons_grid, button);

  // The third row, Seat and Swivel: the stick straight to the seat.
  if (button == ui_SeatButton5 || button == ui_SeatButton6) {
    seat_control_open(button == ui_SeatButton5 ? SeatStick::SEAT : SeatStick::SWIVEL);
    return;
  }
  auto *label = static_cast<lv_obj_t *>(lv_event_get_user_data(e));
  const int axis = seat_button_axis(seat_buttons_grid.row, seat_buttons_grid.col);
  if (!label || axis < 0) {
    return; // any button with no row in the table
  }
  lv_subject_copy_string(&seat_function_subject, lv_label_get_text(label));
  // What the adjustment page's buttons and its two numbers now refer to.
  seat_selected_axis = axis;
  seat_angle_refresh();

  // Spec 04b: the motion's own page, over the function buttons. The joystick
  // moves across with it -- its own group -- onto "-" rather than the back
  // button above, since adjusting is what the page is for.
  lv_obj_set_hidden(ui_SeatAdjustmentPanel, false);
  nav_use_group(seat_adjust_group, ui_SeatScreen);
  seat_adjust_grid.row = 1;
  seat_adjust_grid.col = 0;
  lv_group_focus_obj(seat_adjust_grid.cell[1][0]);
  seat_page = 1;
}

// Declared up with the seat grids, which are what call it. Also the back
// button's, and the screen's arrival: the page left up on the last visit must
// not greet the next one, or the stick's cursor sits on the function buttons
// hidden underneath it.
static void seat_show_buttons_page() {
  lv_obj_set_hidden(ui_SeatAdjustmentPanel, true);
  seat_page = 0;
  nav_use_group(seat_group, ui_SeatScreen);
  // Back to the button the user selected rather than the top-left one: the
  // grid's cursor still holds it, and returning to where you were is less
  // jarring than being bounced to the corner.
  lv_group_focus_obj(seat_buttons_grid.cell[seat_buttons_grid.row][seat_buttons_grid.col]);
}

/////////////////////////////////////////////////////////////////////////////
// BenchGateScreen: the 4-digit PIN
//
// Spec V2 draws the pad as eleven discrete buttons (1-9, 0, backspace) rather
// than the one lv_keyboard the old screen used, so LVGL brings neither the key
// text nor the 2D arrow walk with it: each button carries its digit in
// user_data, and the joystick walks them through the same ButtonGrid the seat
// pages use. The bottom row has no left-hand key, which is the hole
// grid_key_cb steps over.
//
// The four dots above are the only readout. They are not clickable, they just
// show how many digits are in; the export gives them no CHECKED look, so the
// wiring adds one in the theme's text colour.
//
// The PIN is a build-time constant. It gates a bench screen, not anything
// safety-related, so it is a "not by accident" barrier rather than a secret:
// anyone holding the firmware image has it either way.
/////////////////////////////////////////////////////////////////////////////

static constexpr char kRdPin[] = "1234";
static constexpr int kRdPinLen = sizeof(kRdPin) - 1;
static_assert(kRdPinLen == 4, "the bench gate draws exactly four PIN dots");

// The keypad, in the order it is drawn. The last row starts at the middle
// column, so its left cell is a hole. kRdBack is the backspace key's marker.
static constexpr int kRdBack = -1;
static ButtonGrid rd_grid;

// The digits typed so far, NUL-terminated so a full entry is one comparison.
// The length lives in the subject rather than here, because that is what the
// dots are bound to; this array is only ever read to judge a full entry.
static char rd_pin_entry[kRdPinLen + 1];
static lv_subject_t rd_pin_len_subject;

// The line above the dots, which doubles as the rejection notice. A
// subject rather than an lv_label_set_text from the keypad handler, for the
// reason in CLAUDE.md; the buffers are static because the subject stores its
// copy in them and both have to outlive the label bound to them.
// Arrays rather than pointers, so the static_assert below measures the string
// and not the pointer to it.
static constexpr char kRdPinPromptText[] = "Enter PIN to proceed";
static constexpr char kRdPinWrongText[] = "Incorrect PIN - try again";
static char rd_pin_message_buf[32];
static char rd_pin_message_prev_buf[32];
static_assert(sizeof(rd_pin_message_buf) > sizeof(kRdPinWrongText), "label buffer too small");
static lv_subject_t rd_pin_message_subject;

// Empties the entry and puts the prompt back. Runs on every BenchGateScreen
// load, so the PIN is asked again on every visit rather than latching once per
// boot.
static void rd_pin_reset() {
  rd_pin_entry[0] = '\0';
  lv_subject_set_int(&rd_pin_len_subject, 0);
  lv_subject_copy_string(&rd_pin_message_subject, kRdPinPromptText);
}

// Puts the cursor and the focus on one key, by grid index. Used on load so the
// first joystick nudge moves between keys instead of being spent picking one.
static void rd_focus(int index) {
  rd_grid.row = index / kGridMaxCols;
  rd_grid.col = index % kGridMaxCols;
  if (rd_grid.cell[rd_grid.row][rd_grid.col] != nullptr) {
    lv_group_focus_obj(rd_grid.cell[rd_grid.row][rd_grid.col]);
  }
}

// A key on the PIN pad. user_data carries the digit, or kRdBack for backspace;
// nothing else can reach here, so there is no key this has to ignore.
static void rd_keypad_cb(lv_event_t *e) {
  const int digit = static_cast<int>(reinterpret_cast<intptr_t>(lv_event_get_user_data(e)));
  // Touch moves the cursor too, so the joystick carries on from where a finger
  // last landed rather than from where the stick left off.
  grid_sync_cursor(&rd_grid, lv_event_get_target_obj(e));
  int len = lv_subject_get_int(&rd_pin_len_subject);

  if (digit == kRdBack) {
    if (len > 0) {
      rd_pin_entry[--len] = '\0';
      lv_subject_set_int(&rd_pin_len_subject, len);
    }
    return;
  }

  rd_pin_entry[len++] = static_cast<char>('0' + digit);
  rd_pin_entry[len] = '\0';
  lv_subject_set_int(&rd_pin_len_subject, len);
  // Typing clears a previous rejection, so the line reads as a prompt for the
  // entry in progress rather than a verdict on the last one.
  lv_subject_copy_string(&rd_pin_message_subject, kRdPinPromptText);
  if (len < kRdPinLen) {
    return;
  }

  // Judged on the fourth digit rather than on an OK key: the row of dots makes
  // the length obvious, so a confirm step would add nothing. Either branch
  // empties the entry, which is what keeps `len` below kRdPinLen above.
  const bool correct = lv_strcmp(rd_pin_entry, kRdPin) == 0;
  rd_pin_reset();
  if (correct) {
    setting_page_open(kActuatorsPage);
    return;
  }
  lv_subject_copy_string(&rd_pin_message_subject, kRdPinWrongText);
}

/////////////////////////////////////////////////////////////////////////////
// SettingsScreen: pages of -/+ rows
//
// One screen for every setting that is a few numbers. A page is a title, a
// line of instructions and some rows; each row is the export's
// SettingRow component (Parameter1 is only the template, deleted at boot): short
// label, label, value, and - / + buttons that grey out at the ends of the
// range. Up/down move between rows, left/right step the focused one (holding
// the stick repeats), and touch works on the buttons.
//
// Two kinds of page, which differ only in what a step does:
//   settings   settings_spec.h. The step sets the row's subject, clamped to
//              the range; whatever owns that subject applies and saves it.
//   actuators  RAMMP_SEAT_AXIS_TABLE, reached through the PIN (DEBUG
//              ACTUATORS). The HMI owns none of these values: a step publishes a
//              SeatCommand, and a row's number changes only when MibStatus says
//              so. That keeps a limit or an interlock one decision made in one
//              place, instead of two boards disagreeing about where the seat is.
//              Below the seat axes, one row per motor in the MIB's Motors list
//              (see "Motor debug rows").
//
// Memory: the screen and its rows exist only while it is up - see "Screens
// built on demand".
/////////////////////////////////////////////////////////////////////////////

// A row's fixed description, from either table.
struct StepperSpec {
  const char *short_name; // "S1", "M1"
  const char *label;      // "Brightness"
  int32_t min_value;
  int32_t max_value;
  int32_t step;
  uint8_t decimals; // display only: 126 with 1 decimal shows "12.6"
  const char *unit; // appended to the value; nullptr = none
  // What each value reads, min_value first, for a row that picks between
  // named options rather than a number; nullptr = a number.
  const char *const *names = nullptr;
  // Refused while the chair is driving (see setting_step).
  bool locked_only = false;
};

// Everything needed to drive one row, so a key callback or an observer gets it
// all from one user_data pointer.
struct SettingRow {
  StepperSpec spec;
  lv_subject_t *value; // the row's whole truth; kValueUnknown until known
  int index;           // position on the page; on the actuators page, the actuator id
  lv_obj_t *row;       // the SettingRow root; what takes focus
  lv_obj_t *value_label;
  lv_obj_t *minus;
  lv_obj_t *plus;
};

struct SettingPageText {
  const char *title;
  const char *instructions;
};

static constexpr SettingPageText kSettingPageText[] = {
#define SETTINGS_PAGE_ROW(name_, title_, text_) {title_, text_},
    SETTINGS_PAGE_TABLE(SETTINGS_PAGE_ROW)
#undef SETTINGS_PAGE_ROW
};
static constexpr SettingPageText kActuatorsPageText{"DEBUG ACTUATORS",
                                                    "Up/down to pick, left/right or -/+ to move."};

struct SettingParam {
  int page; // SETTINGS_PAGE_*
  StepperSpec spec;
};

static constexpr SettingParam kSettingParams[] = {
#define SETTINGS_PARAM_ROW(page_, name_, short_, label_, min_, max_, step_, dec_, unit_, dflt_)    \
  {SETTINGS_PAGE_##page_, {short_, label_, min_, max_, step_, dec_, unit_}},
    SETTINGS_PARAM_TABLE(SETTINGS_PARAM_ROW)
#undef SETTINGS_PARAM_ROW
};

// The subject each settings parameter steps, in SETTINGS_PARAM_* order. Each
// one's observer applies and saves it.
static lv_subject_t *const kSettingParamValue[] = {
    &brightness_subject,        // SETTINGS_PARAM_BRIGHTNESS
    &theme_subject,             // SETTINGS_PARAM_THEME
    &menu_slide_subject,        // SETTINGS_PARAM_MENU_SLIDE
    &flip_subject,              // SETTINGS_PARAM_FLIP
    &stick_sensitivity_subject, // SETTINGS_PARAM_STICK_SENSITIVITY
    &stick_invert_x_subject,    // SETTINGS_PARAM_STICK_INVERT_X
    &stick_invert_y_subject,    // SETTINGS_PARAM_STICK_INVERT_Y
    &stick_swap_subject,        // SETTINGS_PARAM_STICK_SWAP
    &sounds_subject,            // SETTINGS_PARAM_SOUNDS
    &estop_pin_subject,         // SETTINGS_PARAM_ESTOP_PIN
    &estop_type_subject,        // SETTINGS_PARAM_ESTOP_TYPE
    &drive_start_subject,       // SETTINGS_PARAM_DRIVE_START
};

// What the named rows read, in SETTINGS_PARAM_* order; nullptr = a number.
static constexpr const char *kThemeNames[] = {"Dark", "Day"};
static constexpr const char *kOnOffNames[] = {"Off", "On"};
static constexpr const char *kMirrorNames[] = {"Normal", "Mirror"};
static constexpr const char *kSwapNames[] = {"Normal", "Swap"};
static constexpr const char *kEStopPinNames[] = {"GPIO2", "GPIO47"};   // EStopPin order
static constexpr const char *kEStopTypeNames[] = {"NO", "NC"};         // EStopType order
static constexpr const char *kDriveStartNames[] = {"Stick", "Button"}; // kDriveStart* order
static_assert(static_cast<int>(EStopPin::GPIO47) == SETTINGS_ESTOP_PIN_MAX &&
                  static_cast<int>(EStopType::NC) == SETTINGS_ESTOP_TYPE_MAX,
              "the E-stop rows' range must match EStopPin and EStopType");
static_assert(static_cast<int>(kDriveStartButton) == SETTINGS_DRIVE_START_MAX,
              "the Start driving row's range must match kDriveStart*");
static const char *const *const kSettingParamNames[] = {
    nullptr,          // SETTINGS_PARAM_BRIGHTNESS
    kThemeNames,      // SETTINGS_PARAM_THEME
    kOnOffNames,      // SETTINGS_PARAM_MENU_SLIDE
    kOnOffNames,      // SETTINGS_PARAM_FLIP
    nullptr,          // SETTINGS_PARAM_STICK_SENSITIVITY
    kMirrorNames,     // SETTINGS_PARAM_STICK_INVERT_X
    kMirrorNames,     // SETTINGS_PARAM_STICK_INVERT_Y
    kSwapNames,       // SETTINGS_PARAM_STICK_SWAP
    kOnOffNames,      // SETTINGS_PARAM_SOUNDS
    kEStopPinNames,   // SETTINGS_PARAM_ESTOP_PIN
    kEStopTypeNames,  // SETTINGS_PARAM_ESTOP_TYPE
    kDriveStartNames, // SETTINGS_PARAM_DRIVE_START
};
static_assert(std::size(kSettingParamNames) == SETTINGS_PARAM_COUNT,
              "every settings_spec.h parameter needs its names (or nullptr) here");
static_assert(std::size(kSettingParamValue) == SETTINGS_PARAM_COUNT,
              "every settings_spec.h parameter needs its subject here");

// The most motor rows the actuators page shows; a longer Motors list is cut here.
static constexpr int kMotorRowsMax = 16;
static constexpr int kSettingRowsMax =
    std::max<int>(rammp::kSeatAxisCount + kMotorRowsMax, SETTINGS_PARAM_COUNT);
static SettingRow setting_rows[kSettingRowsMax];
static int setting_row_count; // rows on the page that is up; 0 while the screen is not
static int setting_cursor;    // which row the joystick is on
static lv_group_t *setting_group = nullptr;
// Which page is up: a SETTINGS_PAGE_* or kActuatorsPage. A subject because the
// warning panel depends on it.
static lv_subject_t setting_page_subject;

// Raw value per actuator, in the table's units. Static: the rows' observers
// point at them, and the MCB keeps them current with no page up.
static lv_subject_t seat_axis_value[rammp::kSeatAxisCount];
static uint8_t seat_axis_count; // actuators in the table

// Motor debug rows: the motors come from the MIB's Motors message at run time, not
// from a table compiled in here, so a motor added to or removed from the MIB's axis
// table appears or goes without rebuilding the HMI. LVGL task only (motor_jog_poll_cb
// applies each sample); the rows on screen are rebuilt when motor_list_version moves.
struct MotorRowInfo {
  uint8_t axis_id;
  char state[8];  // the row's short name: "OFF", "ARM", "F2"...
  char label[24]; // the row's label: "Drive L"
};
static MotorRowInfo motor_info[kMotorRowsMax];
static int motor_info_count;
static uint32_t motor_list_version; // +1 when the ids or labels change
static uint32_t motor_rows_version; // what the rows on screen were built from
// Each motor's position in tenths of a radian; kValueUnknown while it is offline.
static lv_subject_t motor_position[kMotorRowsMax];

// What a value reads before it is known - only ever an actuator the MCB has
// not reported yet. Not zero: zero is a position an actuator can genuinely be
// in, and drawing it would be claiming knowledge we do not have. Both buttons
// stay greyed while a row reads this, because commanding an actuator whose
// position is unknown is exactly what the request/response arrangement avoids.
static constexpr int32_t kValueUnknown = INT32_MIN;

// The rejection flash: which actuator was refused, and why. One subject rather
// than two, because the pair is only ever meaningful together and a single
// lv_subject_set_int cannot tear. -1 = nothing being flashed.
static lv_subject_t actuator_reject_subject;
static constexpr int32_t kActuatorRejectNone = -1;
static constexpr uint32_t kActuatorRejectFlashMs = 900;
static uint8_t actuator_reject_id(int32_t packed) { return static_cast<uint8_t>(packed & 0xFF); }

// Formats a raw value the way the row draws it: 126 with decimals=1 -> "12.6",
// then the unit. Built a digit at a time rather than with a "%.*f" style
// format: the value is an integer and must stay one, and LVGL's own printf
// does not promise the '*' width specifier.
static void stepper_format(const StepperSpec &spec, int32_t raw, char *out, size_t out_size) {
  if (spec.names != nullptr && raw >= spec.min_value && raw <= spec.max_value) {
    lv_snprintf(out, out_size, "%s", spec.names[raw - spec.min_value]);
    return;
  }
  char number[16];
  if (spec.decimals == 0) {
    lv_snprintf(number, sizeof(number), "%d", static_cast<int>(raw));
  } else {
    int32_t scale = 1;
    for (uint8_t i = 0; i < spec.decimals; i++) {
      scale *= 10;
    }
    // Split on the magnitude and put the sign back by hand, so -5 with one
    // decimal reads "-0.5" rather than the "0.5" an integer division would give.
    const bool negative = raw < 0;
    const int32_t magnitude = negative ? -raw : raw;
    char digits[12];
    const uint8_t count =
        spec.decimals < sizeof(digits) - 1 ? spec.decimals : (uint8_t)(sizeof(digits) - 1);
    int32_t frac = magnitude % scale;
    for (int i = count - 1; i >= 0; i--) {
      digits[i] = static_cast<char>('0' + frac % 10);
      frac /= 10;
    }
    digits[count] = '\0';
    lv_snprintf(number, sizeof(number), "%s%d.%s", negative ? "-" : "",
                static_cast<int>(magnitude / scale), digits);
  }
  lv_snprintf(out, out_size, "%s%s", number, spec.unit != nullptr ? spec.unit : "");
}

static void set_display_flipped(bool on); // screen flip, beside direct_flush_cb

// Applies and saves one of the UI Settings rows that has no observer of its
// own (brightness and theme do). user_data is its SETTINGS_PARAM_*.
static void setting_store_observer(lv_observer_t *observer, lv_subject_t *subject) {
  const int param =
      static_cast<int>(reinterpret_cast<intptr_t>(lv_observer_get_user_data(observer)));
  const int value = lv_subject_get_int(subject);
  settings_set(param, value);
  switch (param) {
  case SETTINGS_PARAM_FLIP:
    set_display_flipped(value != 0);
    break;
  case SETTINGS_PARAM_STICK_SENSITIVITY:
    stick_sensitivity.store(value);
    break;
  case SETTINGS_PARAM_STICK_INVERT_X:
    stick_invert_x.store(value != 0);
    break;
  case SETTINGS_PARAM_STICK_INVERT_Y:
    stick_invert_y.store(value != 0);
    break;
  case SETTINGS_PARAM_STICK_SWAP:
    stick_swap.store(value != 0);
    break;
  case SETTINGS_PARAM_SOUNDS:
    sounds_on.store(value != 0);
    break;
  case SETTINGS_PARAM_ESTOP_PIN:
  case SETTINGS_PARAM_ESTOP_TYPE:
    hmi_estop.set_input(
        estop_input(static_cast<EStopPin>(settings_get(SETTINGS_PARAM_ESTOP_PIN)),
                    static_cast<EStopType>(settings_get(SETTINGS_PARAM_ESTOP_TYPE))));
    break;
  case SETTINGS_PARAM_DRIVE_START:
    // The Locked screen says which hold drives; the gestures read the subject.
    drive_hint_refresh();
    drive_start_button.store(value == kDriveStartButton);
    break;
  default:
    break; // MENU_SLIDE: read where it is used, nothing to apply
  }
}

// How each seat axis' number is drawn, filled in at startup from the shared
// table. Static because the observers below hold a pointer into it.
static StepperSpec seat_axis_format[rammp::kSeatAxisCount];

// A seat value with its unit, e.g. 126 on a "deg" axis -> "12.6 deg". The space
// is why this is not stepper_format alone: that appends the unit tight against
// the number, which suits a settings row but not a number this size.
static void seat_format(const StepperSpec &spec, int32_t raw, char *out, size_t out_size) {
  if (raw == kValueUnknown) {
    lv_snprintf(out, out_size, "--");
    return;
  }
  char number[16];
  const StepperSpec bare{spec.short_name, spec.label,    spec.min_value, spec.max_value,
                         spec.step,       spec.decimals, nullptr};
  stepper_format(bare, raw, number, sizeof(number));
  lv_snprintf(out, out_size, "%s %s", number, spec.unit != nullptr ? spec.unit : "");
}

// The adjustment page's two numbers: where the selected axis is, and how far it
// goes. Written here rather than bound, because which subject they show changes
// with the function button - see seat_angle_observer.
//
// Spec 04b: the big one is the number, with "°" on an angle -- the word "deg"
// at 264 px was most of the screen -- and the small one says "of 25°", or
// "of 50.0 mm" on a length, where the unit has no symbol to shrink to.
static void seat_angle_refresh() {
  if (seat_selected_axis < 0) {
    return;
  }
  const StepperSpec &spec = seat_axis_format[seat_selected_axis];
  const bool degrees = spec.unit != nullptr && strcmp(spec.unit, "deg") == 0;
  const int32_t raw = lv_subject_get_int(&seat_axis_value[seat_selected_axis]);
  const StepperSpec bare{spec.short_name, spec.label,    spec.min_value, spec.max_value,
                         spec.step,       spec.decimals, nullptr};
  char number[16];
  char text[32];
  if (raw == kValueUnknown) {
    lv_snprintf(text, sizeof(text), "--");
  } else {
    stepper_format(bare, raw, number, sizeof(number));
    lv_snprintf(text, sizeof(text), "%s%s", number, degrees ? "°" : "");
  }
  lv_label_set_text(ui_AngleLabel, text);

  stepper_format(bare, spec.max_value, number, sizeof(number));
  char footer[40];
  lv_snprintf(footer, sizeof(footer), degrees ? "of %s°" : "of %s %s", number,
              spec.unit != nullptr ? spec.unit : "");
  lv_label_set_text(ui_MaxAngleLabel, footer);

  // A long reading ("-42.5°") at 264 px runs into the "of": shrink it, about
  // its bottom-left corner, to fit what the "of" leaves.
  const lv_font_t *font = lv_obj_get_style_text_font(ui_AngleLabel, LV_PART_MAIN);
  const lv_font_t *small = lv_obj_get_style_text_font(ui_MaxAngleLabel, LV_PART_MAIN);
  auto width_of = [](const char *s, const lv_font_t *f) {
    lv_point_t size;
    lv_text_get_size(&size, s, f, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
    return size.x;
  };
  const int32_t wide = width_of(text, font);
  const int32_t room = 660 - width_of(footer, small) - 24;
  const int32_t scale =
      wide > room && wide > 0 ? LV_SCALE_NONE * std::max<int32_t>(room, 1) / wide : LV_SCALE_NONE;
  lv_obj_set_style_transform_pivot_x(ui_AngleLabel, 0, LV_PART_MAIN);
  lv_obj_set_style_transform_pivot_y(ui_AngleLabel, lv_pct(100), LV_PART_MAIN);
  lv_obj_set_style_transform_scale(ui_AngleLabel, scale, LV_PART_MAIN);

  // The preset the motion sits at is the selected one: the negative (spec
  // 04b, "15°" filled).
  for (lv_obj_t *preset :
       {ui_SeatAdjustmentButton3, ui_SeatAdjustmentButton4, ui_SeatAdjustmentButton5}) {
    const lv_obj_t *label = preset == ui_SeatAdjustmentButton3   ? ui_SeatAdjustmentButtonLabel3
                            : preset == ui_SeatAdjustmentButton4 ? ui_SeatAdjustmentButtonLabel4
                                                                 : ui_SeatAdjustmentButtonLabel5;
    lv_obj_set_state(preset, LV_STATE_CHECKED,
                     raw != kValueUnknown &&
                         seat_preset_target(static_cast<size_t>(seat_selected_axis), label) == raw);
  }
}

// One per axis, all pointed at ui_AngleLabel: whichever axis moves, the page
// redraws the one it is showing. Cheaper than it looks - a sample only arrives
// twice a second, and refreshing costs two lv_label_set_text.
static void seat_angle_observer(lv_observer_t *, lv_subject_t *) { seat_angle_refresh(); }

// The number under a function button. An observer for the same reason
// setting_value_observer is one: the value is scaled by its decimals.
static void seat_button_value_observer(lv_observer_t *observer, lv_subject_t *subject) {
  const auto *spec = static_cast<const StepperSpec *>(lv_observer_get_user_data(observer));
  char text[32];
  seat_format(*spec, lv_subject_get_int(subject), text, sizeof(text));
  lv_label_set_text(lv_observer_get_target_obj(observer), text);
}

// The row's number. An observer rather than lv_label_bind_text because the
// value is scaled: bind_text's format string is handed the raw integer.
static void setting_value_observer(lv_observer_t *observer, lv_subject_t *subject) {
  const auto *row = static_cast<const SettingRow *>(lv_observer_get_user_data(observer));
  const int32_t raw = lv_subject_get_int(subject);
  if (raw == kValueUnknown) {
    lv_label_set_text(lv_observer_get_target_obj(observer), "--");
    return;
  }
  char text[24];
  stepper_format(row->spec, raw, text, sizeof(text));
  lv_label_set_text(lv_observer_get_target_obj(observer), text);
}

// Greys each step button when its end of the range is reached, so the limit is
// visible before the user leans on it. One observer setting both buttons
// rather than two lv_obj_bind_state_if_* bindings: the unknown case has to
// grey BOTH, and two bindings writing the same state would undo each other.
static void setting_limits_observer(lv_observer_t *observer, lv_subject_t *subject) {
  const auto *row = static_cast<const SettingRow *>(lv_observer_get_user_data(observer));
  const int32_t raw = lv_subject_get_int(subject);
  const bool known = raw != kValueUnknown;
  lv_obj_set_state(row->minus, LV_STATE_DISABLED, !known || raw <= row->spec.min_value);
  lv_obj_set_state(row->plus, LV_STATE_DISABLED, !known || raw >= row->spec.max_value);
}

// The rejection flash: a red wash behind the refused row's number. The
// BACKGROUND, not the text colour: the label's text colour is themed for both
// DEFAULT and FOCUSED, so a red on DEFAULT would lose to the FOCUSED style on
// the very row the user just pressed. Nothing themes this label's background.
static void actuator_reject_observer(lv_observer_t *observer, lv_subject_t *subject) {
  const auto *row = static_cast<const SettingRow *>(lv_observer_get_user_data(observer));
  lv_obj_t *label = lv_observer_get_target_obj(observer);
  const int32_t packed = lv_subject_get_int(subject);
  const bool rejected = packed != kActuatorRejectNone && actuator_reject_id(packed) == row->index;
  lv_obj_set_style_bg_color(label, lv_palette_main(LV_PALETTE_RED), LV_PART_MAIN);
  lv_obj_set_style_bg_opa(label, rejected ? LV_OPA_COVER : LV_OPA_TRANSP, LV_PART_MAIN);
}

static void actuator_reject_clear_cb(lv_timer_t *timer) {
  lv_timer_pause(timer);
  lv_subject_set_int(&actuator_reject_subject, kActuatorRejectNone);
}

static lv_timer_t *actuator_reject_timer = nullptr;

// Seat values come from the MIB and nowhere else: a press publishes a request, and the
// number on screen moves only when the next MibStatus says the seat moved. The wire
// carries whole units, the screens raw integers, so each field is converted here.
static void seat_apply_state(const rammp::SeatState &seat) {
  for (uint8_t i = 0; i < seat_axis_count; i++) {
    const rammp::SeatAxisSpec &spec = rammp::kSeatAxes[i];
    lv_subject_set_int(&seat_axis_value[i],
                       rammp::seat_raw(spec, rammp::seat_field(seat, spec.id)));
  }
}

// One seat request: an absolute target, clamped to the axis' range, so a lost or repeated
// message cannot drift the seat.
static void seat_request(rammp::SeatAxis axis, int32_t target) {
  const rammp::SeatAxisSpec &spec = rammp::kSeatAxes[rammp::index_of(axis)];
  rtps_comms_publish_seat(
      axis, rammp::seat_units(spec, std::clamp(target, spec.min_value, spec.max_value)));
}

// One step up or down from where the MCB last said the axis is.
static void seat_step(size_t row, int direction) {
  const rammp::SeatAxisSpec &spec = rammp::kSeatAxes[row];
  const int32_t now = lv_subject_get_int(&seat_axis_value[row]);
  const int32_t from = now == kValueUnknown ? spec.min_value : now;
  seat_request(spec.id, from + direction * spec.step);
}

// Puts the joystick cursor on `index`, clamped. Clamping rather than wrapping,
// for the reason in grid_key_cb.
static void setting_focus(int index) {
  if (setting_row_count == 0) {
    return;
  }
  setting_cursor = std::clamp(index, 0, setting_row_count - 1);
  lv_group_focus_obj(setting_rows[setting_cursor].row);
}

// How long a joystick press shows on a step button. Comfortably shorter than
// the 250 ms key repeat, so holding the stick reads as one blink per step.
//
// The pressed state has to be faked because nothing here is a real touch:
// LVGL only sets it from an indev acting on the object itself, and the
// joystick's indev is acting on the row. One timer and one button, rather than
// a timer per press: a press ends the previous one early, and deleting the
// rows only has to forget one pointer for no timer to outlive its button.
static constexpr uint32_t kPressFlashMs = 120;
static lv_timer_t *press_flash_timer = nullptr;
static lv_obj_t *press_flash_button = nullptr;

static void press_flash_end() {
  if (press_flash_button != nullptr) {
    lv_obj_remove_state(press_flash_button, LV_STATE_PRESSED);
    press_flash_button = nullptr;
  }
  lv_timer_pause(press_flash_timer);
}

static void press_flash_cb(lv_timer_t *) { press_flash_end(); }

static void press_flash(lv_obj_t *button) {
  press_flash_end();
  lv_obj_add_state(button, LV_STATE_PRESSED);
  press_flash_button = button;
  lv_timer_reset(press_flash_timer);
  lv_timer_resume(press_flash_timer);
}

// Steps `row` one step in `direction`, and shows the press.
//
// The DISABLED check is not belt-and-braces: LVGL suppresses clicks on a
// disabled object inside the indev, which covers touch, but the joystick path
// reaches the button through lv_obj_send_event and never passes that check.
static void setting_step(const SettingRow *row, int direction) {
  lv_obj_t *button = direction < 0 ? row->minus : row->plus;
  if (lv_obj_has_state(button, LV_STATE_DISABLED)) {
    refusal_feedback(); // at its limit
    return;
  }
  if (row->spec.locked_only && lv_subject_get_int(&locked_subject) == 0) {
    refusal_feedback(); // not while driving
    return;
  }
  const bool actuators = lv_subject_get_int(&setting_page_subject) == kActuatorsPage;
  if (actuators && row->index >= seat_axis_count) {
    return; // a motor row is hold-to-run: motor_jog_poll_cb sends while it is held
  }
  press_flash(button);
  if (actuators) {
    // A request: the value moves only when the MCB's state sample says so.
    seat_step(static_cast<size_t>(row->index), direction < 0 ? -1 : 1);
    return;
  }
  const int32_t now = lv_subject_get_int(row->value);
  lv_subject_set_int(row->value, std::clamp(now + direction * row->spec.step, row->spec.min_value,
                                            row->spec.max_value));
}

// Up/down walk the rows, left/right step the focused one. Holding the stick
// repeats: lv_indev raises LV_EVENT_KEY again every long_press_repeat_time.
static void setting_key_cb(lv_event_t *e) {
  const auto *row = static_cast<const SettingRow *>(lv_event_get_user_data(e));
  switch (lv_event_get_key(e)) {
  case LV_KEY_LEFT:
    setting_step(row, -1);
    return;
  case LV_KEY_RIGHT:
    setting_step(row, +1);
    return;
  case LV_KEY_UP:
    setting_focus(setting_cursor - 1);
    return;
  case LV_KEY_DOWN:
    if (setting_cursor + 1 >= setting_row_count) {
      nav_to_key(); // below the last row is the burger key
      return;
    }
    setting_focus(setting_cursor + 1);
    return;
  default:
    return;
  }
}

// A tap on a step button. Moves the cursor to that row first, so touch and the
// joystick never disagree about which row left/right would act on.
static void setting_step_click_cb(lv_event_t *e) {
  const auto *row = static_cast<const SettingRow *>(lv_event_get_user_data(e));
  setting_focus(row->index);
  setting_step(row, lv_event_get_target_obj(e) == row->minus ? -1 : +1);
}

// A tap on the row itself: focus, nothing else.
static void setting_row_click_cb(lv_event_t *e) {
  setting_focus(static_cast<const SettingRow *>(lv_event_get_user_data(e))->index);
}

// LVGL's click-focus (indev_click_focus in lv_indev.c) remembers the last
// CLICK_FOCUSABLE object a pointer pressed and DEFOCUSES it when the next one
// is pressed. Every lv_obj carries that flag by default, so the step buttons
// took part in it despite being in no group: tapping - and then + sent
// LV_EVENT_DEFOCUSED to -, and lv_obj_event strips LV_STATE_FOCUSED on that
// event, so a button inside a still-focused row dropped out of the focused
// theme. Nothing inside a row should have a focus life of its own, so the flag
// comes off every descendant and setting_focus_cb is left as the only writer
// of LV_STATE_FOCUSED in there. Descendants only: the row itself has to stay
// click-focusable, because that is how a tap on it reaches its group.
static void clear_click_focusable_recursive(lv_obj_t *obj) {
  for (uint32_t i = 0; i < lv_obj_get_child_count(obj); i++) {
    lv_obj_t *child = lv_obj_get_child(obj, i);
    lv_obj_set_click_focusable(child, false);
    clear_click_focusable_recursive(child);
  }
}

// A focused row has to look focused all the way down. LVGL only puts
// LV_STATE_FOCUSED on the object the group focused - the row itself - but the
// export gives every descendant its own MAIN|FOCUSED theme style, so without
// this the row's background would invert while the labels and the -/+ buttons
// on it stayed in the unfocused theme and became unreadable.
static void set_focused_recursive(lv_obj_t *obj, bool focused) {
  if (focused) {
    lv_obj_add_state(obj, LV_STATE_FOCUSED);
  } else {
    lv_obj_remove_state(obj, LV_STATE_FOCUSED);
  }
  for (uint32_t i = 0; i < lv_obj_get_child_count(obj); i++) {
    set_focused_recursive(lv_obj_get_child(obj, i), focused);
  }
}

// Registered for LV_EVENT_FOCUSED and LV_EVENT_DEFOCUSED on each row. The step
// buttons keep their DISABLED state through this: DISABLED and FOCUSED are
// different bits, and only setting_limits_observer writes the one.
static void setting_focus_cb(lv_event_t *e) {
  set_focused_recursive(lv_event_get_target_obj(e), lv_event_get_code(e) == LV_EVENT_FOCUSED);
}

// ErrorBanner6. Raised only on a page that needs the MCB - the
// actuators - and then exactly as on the drive and seat screens: while the
// link is down or the MCB's state is not OK.
static void setting_warning_observer(lv_observer_t *observer, lv_subject_t *) {
  lv_obj_t *panel = lv_observer_get_target_obj(observer);
  if (lv_subject_get_int(&setting_page_subject) != kActuatorsPage || seat_ready()) {
    banner_show(panel, false);
    return;
  }
  fill_drive_blocked_panel(panel, rammp::kHmiLinkLostTitle, rammp::kHmiMcbFaultTitle);
  banner_show(panel, true);
}

// Deleting a row takes its observers and events with it (all bound to the
// object) and drops it from setting_group; the theme manager forgets it too.
static void setting_rows_clear() {
  press_flash_end(); // before its button goes
  for (int i = 0; i < setting_row_count; i++) {
    lv_obj_delete(setting_rows[i].row);
  }
  setting_row_count = 0;
  setting_cursor = 0;
}

static void setting_row_add(const StepperSpec &spec, lv_subject_t *value, bool actuator) {
  SettingRow &entry = setting_rows[setting_row_count];
  entry.spec = spec;
  entry.value = value;
  entry.index = setting_row_count++;
  entry.row = ui_SettingRow_create(ui_SpecificSettingsRows);
  entry.value_label = ui_comp_get_child(entry.row, UI_COMP_SETTINGROW_VALUEBOX_VALUE);
  entry.minus = ui_comp_get_child(entry.row, UI_COMP_SETTINGROW_MINUS);
  entry.plus = ui_comp_get_child(entry.row, UI_COMP_SETTINGROW_PLUS);

  // Fixed for the life of the row - they come from a build-time table - so
  // set once rather than driven through a subject.
  lv_label_set_text(ui_comp_get_child(entry.row, UI_COMP_SETTINGROW_HEAD_NAMES_SHORT),
                    spec.short_name);
  lv_label_set_text(ui_comp_get_child(entry.row, UI_COMP_SETTINGROW_HEAD_NAMES_LABEL), spec.label);

  lv_subject_add_observer_obj(value, setting_value_observer, entry.value_label, &entry);
  lv_subject_add_observer_obj(value, setting_limits_observer, entry.row, &entry);
  if (actuator) {
    lv_subject_add_observer_obj(&actuator_reject_subject, actuator_reject_observer,
                                entry.value_label, &entry);
  }

  lv_group_add_obj(setting_group, entry.row);
  lv_obj_add_event_cb(entry.row, setting_key_cb, LV_EVENT_KEY, &entry);
  lv_obj_add_event_cb(entry.row, setting_row_click_cb, LV_EVENT_CLICKED, &entry);
  lv_obj_add_event_cb(entry.row, setting_focus_cb, LV_EVENT_FOCUSED, nullptr);
  lv_obj_add_event_cb(entry.row, setting_focus_cb, LV_EVENT_DEFOCUSED, nullptr);
  lv_obj_add_event_cb(entry.minus, setting_step_click_cb, LV_EVENT_CLICKED, &entry);
  lv_obj_add_event_cb(entry.plus, setting_step_click_cb, LV_EVENT_CLICKED, &entry);

  // SquareLine exports the state each object was previewed in, and the
  // component was drawn focused throughout - so every row would come up
  // focused at once. Clearing it leaves setting_focus_cb as its only writer.
  set_focused_recursive(entry.row, false);
  clear_click_focusable_recursive(entry.row);
}

// Fills the screen for `page` and shows it. LVGL task (a click handler).
static void setting_page_open(int32_t page) {
  settings_screen_ensure(); // built on demand: see "Screens built on demand"
  setting_rows_clear();
  const SettingPageText &text =
      page == kActuatorsPage ? kActuatorsPageText : kSettingPageText[page];
  lv_label_set_text(ui_SettingsTitle, text.title);
  // text.instructions has nowhere to go yet: the spec-V2 body is a title and
  // the rows, with no line between them. Phase 5 adds one when it lays this
  // screen out properly.
  if (page == kActuatorsPage) {
    const auto &specs = rammp::kSeatAxes;
    for (uint8_t i = 0; i < seat_axis_count; i++) {
      setting_row_add({specs[i].short_name, specs[i].label, specs[i].min_value, specs[i].max_value,
                       specs[i].step, specs[i].decimals, nullptr},
                      &seat_axis_value[i], true);
    }
    // No range: a motor turns as far as it is jogged. Position in tenths of a rad, with no
    // unit, like the seat rows: "0.00 rad" overflowed the value column and scrolled.
    for (int i = 0; i < motor_info_count; i++) {
      setting_row_add(
          {motor_info[i].state, motor_info[i].label, INT32_MIN + 1, INT32_MAX, 1, 1, nullptr},
          &motor_position[i], false);
    }
    motor_rows_version = motor_list_version;
  } else {
    for (int i = 0; i < SETTINGS_PARAM_COUNT; i++) {
      if (kSettingParams[i].page == page) {
        StepperSpec spec = kSettingParams[i].spec;
        spec.names = kSettingParamNames[i];
        // Remapping the stick changes which way a push drives the chair, so
        // it is not done mid-drive.
        // So is moving the e-stop: for a moment it is not watching either pin.
        spec.locked_only = i == SETTINGS_PARAM_STICK_INVERT_X ||
                           i == SETTINGS_PARAM_STICK_INVERT_Y || i == SETTINGS_PARAM_STICK_SWAP ||
                           i == SETTINGS_PARAM_ESTOP_PIN || i == SETTINGS_PARAM_ESTOP_TYPE;
        setting_row_add(spec, kSettingParamValue[i], false);
      }
    }
  }
  lv_subject_set_int(&setting_page_subject, page);
  _ui_screen_change(&ui_SettingsScreen, LV_SCREEN_LOAD_ANIM_NONE, 0, 0,
                    &ui_SettingsScreen_screen_init);
}

/////////////////////////////////////////////////////////////////////////////
// Motor debug rows (the actuators page, below the seat axes)
//
// One row per entry of the MIB's Motors message, in its order: the short name is
// the board's state, the label the MIB's, the number its position. -/+ (or the
// stick left/right on the focused row) is hold-to-run: while one is held,
// motor_jog_poll_cb resends MotorJog every kMotorJogResendMs, and the MIB stops
// the motor when they stop coming. The MIB picks the speed and refuses a jog
// unless it is IDLE with the e-stop clear.
/////////////////////////////////////////////////////////////////////////////

static constexpr uint32_t kMotorJogResendMs = 100; // the spec: at least every 100 ms

static void motor_state_name(const rammp::MotorSummary &m, char *out, size_t out_size) {
  if (m.online == 0) {
    lv_snprintf(out, out_size, "OFF");
    return;
  }
  switch (m.state) {
  case rammp::BoardState::DISARMED:
    lv_snprintf(out, out_size, "DIS");
    return;
  case rammp::BoardState::ARMED:
    lv_snprintf(out, out_size, "ARM");
    return;
  case rammp::BoardState::SAFE_STOPPING:
    lv_snprintf(out, out_size, "STP");
    return;
  case rammp::BoardState::HOLDING:
    lv_snprintf(out, out_size, "HLD");
    return;
  case rammp::BoardState::FAULT:
    lv_snprintf(out, out_size, "F%u", static_cast<unsigned>(m.fault_code));
    return;
  }
  lv_snprintf(out, out_size, "?%u", static_cast<unsigned>(m.state));
}

// The latest Motors sample, handed from the RTPS task to the LVGL task. Its own lock,
// held only for the copy: an RTPS worker must never wait on lvgl_mutex. A screen build
// holds that for up to a second, and with only two reader workers, two handlers stuck
// behind it starve the e-stop's reader until the MIB's deadman latches.
static std::mutex motors_rx_mutex;
static rammp::Motors motors_rx;
static bool motors_rx_new = false;

static void motors_receive(const rammp::Motors &m) { // RTPS task
  std::lock_guard<std::mutex> lock(motors_rx_mutex);
  motors_rx = m;
  motors_rx_new = true;
}

// A Motors sample. LVGL task: data and subjects only, the rows themselves are
// rebuilt by the poll.
static void motors_apply(const rammp::Motors &m) {
  const int count = std::min<int>(static_cast<int>(m.motors.size()), kMotorRowsMax);
  bool changed = count != motor_info_count;
  for (int i = 0; i < count; i++) {
    const rammp::MotorSummary &motor = m.motors[i];
    MotorRowInfo &info = motor_info[i];
    if (info.axis_id != motor.axis_id ||
        strncmp(info.label, motor.label.c_str(), sizeof(info.label) - 1) != 0) {
      changed = true;
      info.axis_id = motor.axis_id;
      lv_snprintf(info.label, sizeof(info.label), "%s", motor.label.c_str());
    }
    motor_state_name(motor, info.state, sizeof(info.state));
    lv_subject_set_int(&motor_position[i],
                       motor.online != 0 ? static_cast<int32_t>(std::lround(motor.position * 10.0f))
                                         : kValueUnknown);
  }
  motor_info_count = count;
  if (changed) {
    motor_list_version++;
  }
}

// LVGL task. Keeps the motor rows in step with the list, and sends the jog for the
// one held, or a single stop when the hold ends.
static void motor_jog_poll_cb(lv_timer_t *) {
  static int held_axis = -1; // the axis being jogged; -1 = none
  std::optional<rammp::Motors> sample;
  {
    std::lock_guard<std::mutex> lock(motors_rx_mutex);
    if (motors_rx_new) {
      sample = std::move(motors_rx);
      motors_rx_new = false;
    }
  }
  if (sample) {
    motors_apply(*sample);
  }
  const bool up = lv_screen_active() == ui_SettingsScreen &&
                  lv_subject_get_int(&setting_page_subject) == kActuatorsPage;
  if (up && motor_rows_version != motor_list_version) {
    setting_page_open(kActuatorsPage); // a motor came or went: the rows follow the list
  }
  int axis = -1;
  int8_t direction = 0;
  for (int i = seat_axis_count; up && i < setting_row_count && direction == 0; i++) {
    const SettingRow &row = setting_rows[i];
    const MotorRowInfo &info = motor_info[i - seat_axis_count];
    lv_obj_t *name = ui_comp_get_child(row.row, UI_COMP_SETTINGROW_HEAD_NAMES_SHORT);
    if (strcmp(lv_label_get_text(name), info.state) != 0) {
      lv_label_set_text(name, info.state); // only on a change: a set redraws the row
    }
    const uint32_t key = setting_cursor == i ? joy_key.load() : 0;
    const bool minus = !lv_obj_has_state(row.minus, LV_STATE_DISABLED) &&
                       (lv_obj_has_state(row.minus, LV_STATE_PRESSED) || key == LV_KEY_LEFT);
    const bool plus = !lv_obj_has_state(row.plus, LV_STATE_DISABLED) &&
                      (lv_obj_has_state(row.plus, LV_STATE_PRESSED) || key == LV_KEY_RIGHT);
    if (minus != plus) {
      axis = info.axis_id;
      direction = plus ? 1 : -1;
    }
  }
  if (direction != 0) {
    rtps_comms_publish_motor_jog(static_cast<uint8_t>(axis), direction);
  } else if (held_axis >= 0) {
    rtps_comms_publish_motor_jog(static_cast<uint8_t>(held_axis), 0); // let go: stop now
  }
  held_axis = axis;
}

/////////////////////////////////////////////////////////////////////////////
// SkunkWorksScreen: a grid of one-press actions
//
// The menu's Skunk Works row. One tile per entry in actions_spec.h: the spec
// gives each its title, subtitle and whether it needs the MCB; kActionRun below
// says what it does. The stick walks the tiles as a grid; the stick button (or
// a tap) runs the focused one.
//
// A button that needs the MCB greys out while mcb_ready() is false, so it says
// nothing would happen before anyone presses it - and the local actions stay
// reachable, which a full-screen banner would not allow.
//
// Like the SettingsScreen, the screen and its tiles exist only
// while it is up - see "Screens built on demand".
/////////////////////////////////////////////////////////////////////////////

// What each action does. LVGL task (a click).
static void action_haptic_test() {
  haptic_play(espp::Drv2605::Waveform::ALERT_1000MS, kHapticBuzzSlots);
}

static void action_self_test() { selftest_request(SelfTestTrigger::LOCAL, 0); }

// An RTPS command: the request a "+" press on the actuators page makes. The
// seat moves only if the MCB agrees, and a refusal flashes on that page.
static void action_seat_up() { seat_step(rammp::index_of(rammp::SeatAxis::ELEVATION), +1); }

// Push assist (rammp-rtps#18): asked for here until the menu has a row for it, then
// home, where the Locked screen shows the mode or the refusal.
static void action_push_assist() {
  push_assist_ask();
  nav_home();
}

// Base poses (the Lift Drive base): the same grid refilled with pose tiles. Deferred: this
// runs inside the tile's own click, and the page rebuild deletes that tile.
static void base_poses_open();
static void action_base_poses() {
  lv_async_call([](void *) { base_poses_open(); }, nullptr);
}

static void action_release_brakes(); // BaseCommand RELEASE / ENGAGE_BRAKES, defined with
static void action_engage_brakes();  // ProtoBOB's brake handling below
static void action_protobob(); // ProtoBOB, defined with its screen below
static void protobob_tile_subtitle(lv_obj_t *tile);
static void action_seat_while_driving(); // ProtoBOB's seat page while driving, same place
static void seat_drive_tile_subtitle(lv_obj_t *tile);
static void action_restart_hmi() {
  static espp::Logger action_logger({.tag = "actions", .level = espp::Logger::Verbosity::INFO});
  action_logger.warn("restart requested from the actions screen");
  esp_restart();
}

// In actions_spec.h order.
static void (*const kActionRun[])() = {
    action_haptic_test, // ACTION_HAPTIC_TEST
    action_self_test,   // ACTION_SELF_TEST
    action_seat_up,     // ACTION_SEAT_UP
    action_push_assist, // ACTION_PUSH_ASSIST
    action_base_poses,  // ACTION_BASE_POSES
    fps_toggle,         // ACTION_FPS_COUNTER
    action_release_brakes, // ACTION_RELEASE_BRAKES
    action_engage_brakes,  // ACTION_ENGAGE_BRAKES
    action_protobob,    // ACTION_PROTOBOB
    action_seat_while_driving, // ACTION_SEAT_WHILE_DRIVING
    action_restart_hmi, // ACTION_RESTART_HMI
};
static_assert(std::size(kActionRun) == ACTION_COUNT,
              "every actions_spec.h entry needs its function here");

// What a tile needs to be live (actions_spec.h's last column).
enum class ActionNeeds : uint8_t {
  kNothing = 0,
  kMcb = 1,  // mcb_ready()
  kIdle = 2, // the MIB idle (seat_ready() reads exactly that)
};

struct ActionSpec {
  const char *title;
  const char *subtitle;
  ActionNeeds needs;
};

static constexpr ActionSpec kActionSpecs[] = {
#define ACTIONS_ROW(name_, title_, subtitle_, needs_)                                              \
  {title_, subtitle_, static_cast<ActionNeeds>(needs_)},
    ACTIONS_TABLE(ACTIONS_ROW)
#undef ACTIONS_ROW
};

// Tiles on the grid: the actions, or the Base poses page (status + 9 poses).
static constexpr int kActionTilesMax = 16;
static_assert(ACTION_COUNT <= kActionTilesMax, "raise kActionTilesMax");
static lv_obj_t *action_buttons[kActionTilesMax];
static int action_button_count; // buttons on screen; 0 while it is not up
static int action_cursor;       // which button the joystick is on
static int action_cols = 1;     // tiles per row, measured once they are laid out
static lv_group_t *actions_group = nullptr;

// A tile the MCB could not act on right now. Not LV_STATE_DISABLED: LVGL drops
// every input event aimed at a disabled object, LV_EVENT_KEY included, so the
// joystick's cursor landing on a greyed tile could never leave it again. A
// user state greys it the same way and leaves it walkable; action_click_cb is
// what refuses to run it.
static constexpr lv_state_t kActionUnavailable = LV_STATE_USER_2;
static constexpr lv_style_selector_t kActionUnavailableStyle =
    static_cast<lv_style_selector_t>(LV_PART_MAIN) |
    static_cast<lv_style_selector_t>(kActionUnavailable);

// Clamped rather than wrapped, for the reason in grid_key_cb.
static void action_focus(int index) {
  if (action_button_count == 0) {
    return;
  }
  action_cursor = std::clamp(index, 0, action_button_count - 1);
  lv_group_focus_obj(action_buttons[action_cursor]);
}

// Greys an MCB action while the MCB could not act on it. Bound to every
// subject mcb_ready() reads, so it follows the link and the state both.
static void action_ready_observer(lv_observer_t *observer, lv_subject_t *) {
  lv_obj_set_state(lv_observer_get_target_obj(observer), kActionUnavailable, !mcb_ready());
}
// The same for a tile that needs the MIB idle.
static void action_idle_observer(lv_observer_t *observer, lv_subject_t *) {
  lv_obj_set_state(lv_observer_get_target_obj(observer), kActionUnavailable, !seat_ready());
}

// A tap, or the stick button on the focused one (the keypad indev turns ENTER
// into LV_EVENT_CLICKED). A greyed tile takes the press and does nothing.
static void action_click_cb(lv_event_t *e) {
  lv_obj_t *button = lv_event_get_target_obj(e);
  if (lv_obj_has_state(button, kActionUnavailable)) {
    refusal_feedback(); // felt, like a refusal
    return;
  }
  const auto index = static_cast<int>(reinterpret_cast<intptr_t>(lv_event_get_user_data(e)));
  action_focus(index);
  kActionRun[index]();
}

// The tiles are a grid (the flex panel wraps them action_cols to a row), so
// the stick walks them as one: up and down a row, left and right along it.
// The keypad indev hands arrow keys to the focused object rather than moving
// the group itself.
static void action_key_cb(lv_event_t *e) {
  // The cursor is the tile that holds focus: coming back up from the burger
  // key, the group moved focus without telling action_cursor.
  const lv_obj_t *here = lv_event_get_target_obj(e);
  for (int i = 0; i < action_button_count; i++) {
    if (action_buttons[i] == here) {
      action_cursor = i;
    }
  }
  const int col = action_cursor % action_cols;
  switch (lv_event_get_key(e)) {
  case LV_KEY_UP:
    if (action_cursor >= action_cols) {
      action_focus(action_cursor - action_cols);
    }
    return;
  case LV_KEY_DOWN:
    if (action_cursor + action_cols >= action_button_count) {
      // No tile below. On the last row that means the burger key; on a
      // short last row seen from above, the last tile.
      if (action_cursor / action_cols == (action_button_count - 1) / action_cols) {
        nav_to_key();
      } else {
        action_focus(action_button_count - 1);
      }
      return;
    }
    action_focus(action_cursor + action_cols);
    return;
  case LV_KEY_LEFT:
    if (col > 0) {
      action_focus(action_cursor - 1);
    }
    return;
  case LV_KEY_RIGHT:
    if (col + 1 < action_cols && action_cursor + 1 < action_button_count) {
      action_focus(action_cursor + 1);
    }
    return;
  default:
    return;
  }
}

// Deleting a button takes its observers and events with it and drops it from
// actions_group; the theme manager forgets it too.
static bool base_poses_up = false; // the grid shows the Base poses page (base_poses_open)
static void base_poses_forget();

static void actions_clear() {
  for (int i = 0; i < action_button_count; i++) {
    lv_obj_delete(action_buttons[i]);
  }
  action_button_count = 0;
  action_cursor = 0;
  base_poses_forget(); // its tiles were among those
}

// Builds the buttons and shows the screen. LVGL task (a hold gesture).
static void actions_open() {
  actions_screen_ensure(); // built on demand: see "Screens built on demand"
  actions_clear();
  base_poses_up = false; // the menu's Skunk Works row: the actions, not the poses
  for (int i = 0; i < ACTION_COUNT; i++) {
    const ActionSpec &spec = kActionSpecs[i];
    lv_obj_t *button = ui_SlotTile_create(ui_GenericActionsFlexPanel);
    action_buttons[action_button_count++] = button;
    lv_label_set_text(ui_comp_get_child(button, UI_COMP_SLOTTILE_SLOTBOX_SLOTTITLE), spec.title);
    lv_label_set_text(ui_comp_get_child(button, UI_COMP_SLOTTILE_SLOTBOX_SLOTSUBTITLE),
                      spec.subtitle);
    // The same cursor as every other button; greyed fades the whole tile.
    nav_focus_ring(button);
    lv_obj_set_style_opa(button, LV_OPA_40, kActionUnavailableStyle);
    if (spec.needs == ActionNeeds::kMcb) {
      bind_to_drive_blocked_cause(button, action_ready_observer);
    } else if (spec.needs == ActionNeeds::kIdle) {
      bind_to_drive_blocked_cause(button, action_idle_observer);
    }
    lv_group_add_obj(actions_group, button);
    lv_obj_add_event_cb(button, action_key_cb, LV_EVENT_KEY, nullptr);
    lv_obj_add_event_cb(button, action_click_cb, LV_EVENT_CLICKED,
                        reinterpret_cast<void *>(static_cast<intptr_t>(i)));
    // Only the button takes part in focus; see clear_click_focusable_recursive.
    clear_click_focusable_recursive(button);
    if (i == ACTION_PROTOBOB) {
      protobob_tile_subtitle(button); // says whether it is on
    }
    if (i == ACTION_SEAT_WHILE_DRIVING) {
      seat_drive_tile_subtitle(button);
    }
  }
  // Tiles per row: however many share the first tile's row once the flex
  // panel has wrapped them. Measured rather than assumed, so a SquareLine
  // change to the tile or the panel width needs nothing here.
  action_cols = 1;
  if (action_button_count > 0) {
    lv_obj_update_layout(ui_GenericActionsFlexPanel);
    const int32_t first_y = lv_obj_get_y(action_buttons[0]);
    action_cols = 0;
    for (int i = 0; i < action_button_count && lv_obj_get_y(action_buttons[i]) == first_y; i++) {
      action_cols++;
    }
  }
  _ui_screen_change(&ui_SkunkWorksScreen, LV_SCREEN_LOAD_ANIM_NONE, 0, 0,
                    &ui_SkunkWorksScreen_screen_init);
}

/////////////////////////////////////////////////////////////////////////////
// Base poses: HOLO / FWD / HOME / heights for the Lift Drive base (2026-12-02)
//
// Skunk Works' "Base poses" tile refills the same grid with a status tile and one tile per
// pose; the menu's Skunk Works row brings the actions back. HOME is all six wheels down, the
// chassis level, 3 in off the floor; 4 .. 9 in are ride heights. Hold-to-run: while a pose
// tile is held -- a finger on it, or the stick button held with the cursor on it --
// base_pose_poll_cb sends BasePoseCommand every kBasePoseResendMs; letting go sends NONE
// (stop now), and the base stops on its own 300 ms after the last one. The base decides
// everything: BaseStatus.allowed greys what it would refuse from where it is (a height never
// goes straight to HOLO / FWD, nor back), and its reason shows on the status tile.
// Spec: base_message.hpp, a local draft not yet in rammp-rtps. Built in code on this grid,
// with no SquareLine change; a proper screen belongs in pace-hmi-gui.
/////////////////////////////////////////////////////////////////////////////

static constexpr uint32_t kBasePoseResendMs = 100;        // the spec: at least every 100 ms
static constexpr int64_t kBaseStatusStaleUs = 1'000'000;  // BaseStatus comes every 200 ms

struct BasePoseTile {
  const char *title;
  rammp::BasePose pose;
  uint8_t height_in; // HOME / HEIGHT
  uint16_t bit;      // BaseStatus.allowed
};
static const BasePoseTile kBasePoseTiles[] = {
    {"HOLO", rammp::BasePose::HOLONOMIC, 0, rammp::kBaseAllowHolonomic},
    {"FWD", rammp::BasePose::FORWARD, 0, rammp::kBaseAllowForward},
    {"HOME", rammp::BasePose::HOME, 3, rammp::base_allow_height(3)},
    {"4 in", rammp::BasePose::HEIGHT, 4, rammp::base_allow_height(4)},
    {"5 in", rammp::BasePose::HEIGHT, 5, rammp::base_allow_height(5)},
    {"6 in", rammp::BasePose::HEIGHT, 6, rammp::base_allow_height(6)},
    {"7 in", rammp::BasePose::HEIGHT, 7, rammp::base_allow_height(7)},
    {"8 in", rammp::BasePose::HEIGHT, 8, rammp::base_allow_height(8)},
    {"9 in", rammp::BasePose::HEIGHT, 9, rammp::base_allow_height(9)},
};
static constexpr int kBasePoseTileCount = static_cast<int>(std::size(kBasePoseTiles));
static_assert(kBasePoseTileCount + 1 <= kActionTilesMax, "raise kActionTilesMax");

// The latest BaseStatus, handed from the RTPS task to the LVGL task under its own lock,
// held only for the copy (an RTPS worker must never wait on lvgl_mutex: see motors_receive).
static std::mutex base_status_rx_mutex;
static rammp::BaseStatus base_status_rx;
static bool base_status_rx_new = false;
static int64_t base_status_rx_us = 0;

static void base_status_receive(const rammp::BaseStatus &s) { // RTPS task
  std::lock_guard<std::mutex> lock(base_status_rx_mutex);
  base_status_rx = s;
  base_status_rx_new = true;
  base_status_rx_us = esp_timer_get_time();
}

// LVGL task from here on.
static rammp::BaseStatus base_status;
static int64_t base_status_us = 0; // 0 = never
static lv_obj_t *base_status_tile = nullptr;
static lv_obj_t *base_pose_buttons[kBasePoseTileCount];

static void base_poses_forget() {
  base_status_tile = nullptr;
  std::fill(std::begin(base_pose_buttons), std::end(base_pose_buttons), nullptr);
}

static void base_pose_name(rammp::BasePose pose, uint8_t height_in, char *out, size_t size) {
  switch (pose) {
  case rammp::BasePose::HOLONOMIC: lv_snprintf(out, size, "HOLO"); return;
  case rammp::BasePose::FORWARD: lv_snprintf(out, size, "FWD"); return;
  case rammp::BasePose::HOME: lv_snprintf(out, size, "HOME"); return;
  case rammp::BasePose::HEIGHT: lv_snprintf(out, size, "%u in", static_cast<unsigned>(height_in)); return;
  default: lv_snprintf(out, size, "?"); return;
  }
}

static void base_tile_text(lv_obj_t *tile, uint32_t child, const char *text) {
  lv_obj_t *label = ui_comp_get_child(tile, child);
  if (strcmp(lv_label_get_text(label), text) != 0) {
    lv_label_set_text(label, text); // only on a change: a set redraws the tile
  }
}

static bool base_status_fresh() {
  return base_status_us != 0 && esp_timer_get_time() - base_status_us < kBaseStatusStaleUs;
}

// The tiles from the latest BaseStatus: greyed unless the base would take that press now
// (and the MIB is idle: seat_ready), "here" on the pose it is at, progress on the target.
static void base_poses_refresh() {
  if (!base_poses_up || base_status_tile == nullptr) {
    return;
  }
  const bool fresh = base_status_fresh();
  const rammp::BaseStatus &st = base_status;
  char title[48];
  char sub[112];
  char where[24];
  char target[24];
  base_pose_name(st.target, st.target_height_in, target, sizeof(target));
  if (!fresh) {
    lv_snprintf(title, sizeof(title), "Base: no status");
    lv_snprintf(sub, sizeof(sub), "Nothing from the base (link, or base firmware)");
  } else {
    if (st.pose != rammp::BasePose::NONE) {
      base_pose_name(st.pose, st.height_in, where, sizeof(where));
    } else if (st.height_in != 0) {
      lv_snprintf(where, sizeof(where), "level, ~%u in", static_cast<unsigned>(st.height_in));
    } else {
      lv_snprintf(where, sizeof(where), "between poses");
    }
    lv_snprintf(title, sizeof(title), "Base: %s", where);
    switch (st.move) {
    case rammp::BaseMoveState::MOVING:
      lv_snprintf(sub, sizeof(sub), "Moving to %s, %u%%", target, static_cast<unsigned>(st.progress_pct));
      break;
    case rammp::BaseMoveState::REACHED:
      lv_snprintf(sub, sizeof(sub), "Reached %s", target);
      break;
    case rammp::BaseMoveState::REFUSED:
      lv_snprintf(sub, sizeof(sub), "%s refused: %s", target, st.reason.c_str());
      break;
    case rammp::BaseMoveState::STOPPED:
      lv_snprintf(sub, sizeof(sub), "%s stopped: %s", target, st.reason.c_str());
      break;
    default:
      lv_snprintf(sub, sizeof(sub), "%s",
                  seat_ready() ? "Hold a tile to move; let go to stop"
                               : "Stop driving first (the base must be idle)");
      break;
    }
  }
  base_tile_text(base_status_tile, UI_COMP_SLOTTILE_SLOTBOX_SLOTTITLE, title);
  base_tile_text(base_status_tile, UI_COMP_SLOTTILE_SLOTBOX_SLOTSUBTITLE, sub);
  const bool idle = seat_ready();
  for (int i = 0; i < kBasePoseTileCount; i++) {
    lv_obj_t *button = base_pose_buttons[i];
    if (button == nullptr) {
      continue;
    }
    const BasePoseTile &t = kBasePoseTiles[i];
    // A held tile stays live: the base's "allowed" follows where it is, and part way through
    // a move that can leave out the very pose it is going to.
    const bool held = lv_obj_has_state(button, LV_STATE_PRESSED);
    const bool allowed = fresh && idle && (st.allowed & t.bit) != 0;
    lv_obj_set_state(button, kActionUnavailable, !allowed && !held);
    const bool here = fresh && st.pose == t.pose &&
                      (t.height_in == 0 || st.height_in == t.height_in);
    const bool going = fresh && st.move == rammp::BaseMoveState::MOVING && st.target == t.pose &&
                       (t.height_in == 0 || st.target_height_in == t.height_in);
    char tile_sub[24] = "";
    if (going) {
      lv_snprintf(tile_sub, sizeof(tile_sub), "moving %u%%", static_cast<unsigned>(st.progress_pct));
    } else if (here) {
      lv_snprintf(tile_sub, sizeof(tile_sub), "here");
    }
    base_tile_text(button, UI_COMP_SLOTTILE_SLOTBOX_SLOTSUBTITLE, tile_sub);
  }
}

// A tap, or the stick button, on a pose tile: the hold is what moves (base_pose_poll_cb),
// so a click only says no when the tile is greyed.
static void base_pose_click_cb(lv_event_t *e) {
  if (lv_obj_has_state(lv_event_get_target_obj(e), kActionUnavailable)) {
    refusal_feedback();
  }
}

static lv_obj_t *base_tile_add(const char *title) {
  lv_obj_t *button = ui_SlotTile_create(ui_GenericActionsFlexPanel);
  action_buttons[action_button_count++] = button;
  lv_label_set_text(ui_comp_get_child(button, UI_COMP_SLOTTILE_SLOTBOX_SLOTTITLE), title);
  lv_label_set_text(ui_comp_get_child(button, UI_COMP_SLOTTILE_SLOTBOX_SLOTSUBTITLE), "");
  nav_focus_ring(button);
  lv_obj_set_style_opa(button, LV_OPA_40, kActionUnavailableStyle);
  lv_group_add_obj(actions_group, button);
  lv_obj_add_event_cb(button, action_key_cb, LV_EVENT_KEY, nullptr);
  clear_click_focusable_recursive(button);
  return button;
}

// Builds the Base poses page on the Skunk Works grid. LVGL task (lv_async_call).
static void base_poses_open() {
  actions_screen_ensure();
  actions_clear();
  base_poses_up = true;
  base_status_tile = base_tile_add("Base");
  for (int i = 0; i < kBasePoseTileCount; i++) {
    lv_obj_t *button = base_tile_add(kBasePoseTiles[i].title);
    lv_obj_add_event_cb(button, base_pose_click_cb, LV_EVENT_CLICKED, nullptr);
    base_pose_buttons[i] = button;
  }
  action_cols = 1; // as actions_open: measured once laid out
  lv_obj_update_layout(ui_GenericActionsFlexPanel);
  const int32_t first_y = lv_obj_get_y(action_buttons[0]);
  action_cols = 0;
  for (int i = 0; i < action_button_count && lv_obj_get_y(action_buttons[i]) == first_y; i++) {
    action_cols++;
  }
  base_poses_refresh();
  if (lv_screen_active() != ui_SkunkWorksScreen) {
    _ui_screen_change(&ui_SkunkWorksScreen, LV_SCREEN_LOAD_ANIM_NONE, 0, 0,
                      &ui_SkunkWorksScreen_screen_init);
  } else {
    action_focus(1); // already up (from its own tile): the cursor on HOLO
  }
}

// LVGL task, every kBasePoseResendMs: takes the latest BaseStatus, refreshes the tiles,
// and sends the pose of the tile held -- or one NONE when the hold ends.
static void base_pose_poll_cb(lv_timer_t *) {
  static int held = -1; // the tile being held; -1 = none
  static uint8_t seq = 0;
  {
    std::lock_guard<std::mutex> lock(base_status_rx_mutex);
    if (base_status_rx_new) {
      base_status = base_status_rx;
      base_status_us = base_status_rx_us;
      base_status_rx_new = false;
    }
  }
  base_poses_refresh();
  int now_held = -1;
  if (base_poses_up && lv_screen_active() == ui_SkunkWorksScreen && nav_menu_open == nullptr) {
    for (int i = 0; i < kBasePoseTileCount && now_held < 0; i++) {
      lv_obj_t *button = base_pose_buttons[i];
      if (button == nullptr) {
        continue;
      }
      const bool pressed = lv_obj_has_state(button, LV_STATE_PRESSED) ||
                           (joy_button_held() && lv_group_get_focused(actions_group) == button);
      // A new hold needs a live tile; one already going keeps going while held.
      if (pressed && (i == held || !lv_obj_has_state(button, kActionUnavailable))) {
        now_held = i;
      }
    }
  }
  if (now_held >= 0) {
    if (now_held != held) {
      seq++; // a new press: the base starts a move only on a new seq
    }
    const BasePoseTile &t = kBasePoseTiles[now_held];
    rtps_comms_publish_base_pose(t.pose, t.height_in, seq);
  } else if (held >= 0) {
    rtps_comms_publish_base_pose(rammp::BasePose::NONE, 0, seq); // let go: stop now
  }
  held = now_held;
}


/////////////////////////////////////////////////////////////////////////////
// ProtoBOB: the test drive screen for the Lift Drive base and the STEM seat (2026-12-03)
//
// Skunk Works' "ProtoBOB" tile switches it in (kept in protobob.txt across restarts; only
// while locked). With it on, the chair has three states instead of two:
//
//   Locked   the Locked screen; the brakes are on. The unlock hold sends BaseCommand
//            RELEASE_BRAKES (protobob_release) instead of asking to drive.
//   Active   BaseStatus.brakes RELEASED: the ProtoBOB screen. The stick sends centred; the
//            base poses and the seat / swivel moves work (press and hold to confirm, then
//            they run on their own: protobob.cpp).
//   Driving  Drive confirmed and the MIB ENABLED: the stick drives, on either page; the seat
//            moves too if Skunk Works > Seat while driving is on (seatdrive.txt, default on).
//
// DISABLE / BRAKE, the stick's top button and the burger key all send ENGAGE_BRAKES (and a
// DriveCommand DISABLE): back to Locked once the base reports the brakes on. The screens
// follow the base, never the button: protobob_follow_state opens on RELEASED (or driving)
// and locks on ENGAGED, whoever caused it. Spec: base_message.hpp Rev C.
/////////////////////////////////////////////////////////////////////////////

static constexpr char kProtoBobFile[] = "protobob.txt";
static constexpr char kSeatDriveFile[] = "seatdrive.txt"; // "0" = off; anything else / none = on
static bool seat_while_driving = true;
static constexpr int kBaseCommandRepeats = 3;                     // one-shot, sent 3 x 100 ms
static constexpr int64_t kProtoBobReleaseUs = 4'000'000;          // every drive switching on
static constexpr int64_t kProtoBobBrakeConfirmUs = 1'000'000;     // then resend, and say so
static constexpr int64_t kSeatStatusStaleUs = kBaseStatusStaleUs; // the same 200 ms stream

// The latest SeatMoveStatus, handed over as BaseStatus is (base_status_receive).
static std::mutex seat_status_rx_mutex;
static rammp::SeatMoveStatus seat_status_rx;
static bool seat_status_rx_new = false;
static int64_t seat_status_rx_us = 0;
static void seat_move_status_receive(const rammp::SeatMoveStatus &s) { // RTPS task
  std::lock_guard<std::mutex> lock(seat_status_rx_mutex);
  seat_status_rx = s;
  seat_status_rx_new = true;
  seat_status_rx_us = esp_timer_get_time();
}
static rammp::SeatMoveStatus seat_status; // LVGL task
static int64_t seat_status_us = 0;

// BaseCommand: one-shot per seq, repeated by protobob_poll_cb for the best-effort link.
static uint8_t base_command_seq = 0;
static rammp::BaseAction base_command_action = rammp::BaseAction::NONE;
static int base_command_left = 0;
static void base_command_send() {
  if (base_command_left > 0) {
    base_command_left--;
    rtps_comms_publish_base_command(base_command_action, base_command_seq);
  }
}
static void base_command(rammp::BaseAction action) {
  base_command_seq++;
  base_command_action = action;
  base_command_left = kBaseCommandRepeats;
  base_command_send(); // the first one now
}

static int64_t protobob_release_until_us = 0; // asked to release, waiting for RELEASED
static bool protobob_brake_asked = false;      // asked to brake, waiting for ENGAGED
static bool protobob_brake_then_menu = false;  // ... by the burger key: the menu follows
static int64_t protobob_brake_sent_us = 0;    // the first ask, for the "not confirmed" notice
static int64_t protobob_brake_resent_us = 0;  // the latest

static bool rtps_connected() {
  return static_cast<RtpsLinkState>(lv_subject_get_int(&rtps_link_subject)) ==
         RtpsLinkState::CONNECTED;
}
static rammp::MibSystemState mib_state() {
  return static_cast<rammp::MibSystemState>(lv_subject_get_int(&mib_state_subject));
}

// The unlock hold may ask: a live link and base status, no e-stop, and the MIB either idle
// or in the ERROR it reports while the brakes are on (the base's only ERROR). The base
// decides the rest, and says why in MibStatus.error_message if it refuses.
static bool protobob_ready() {
  const auto state = mib_state();
  return lv_subject_get_int(&estop_subject) == kEStopNone && rtps_connected() &&
         (state == rammp::MibSystemState::IDLE || state == rammp::MibSystemState::ERROR) &&
         base_status_fresh() && base_status.brakes != rammp::BaseBrakes::UNKNOWN;
}

static void protobob_release() {
  if (!protobob_ready()) {
    lock_visual_rest();
    entry_refused_show(kRefusedDrive, kDriveRefusedShowMs);
    refusal_feedback();
    return;
  }
  // From here the stick drives only once it has been let go, as after any unlock.
  stick_wait_centre.store(true);
  lock_visual_wait();
  base_command(rammp::BaseAction::RELEASE_BRAKES);
  protobob_release_until_us = esp_timer_get_time() + kProtoBobReleaseUs;
}

static void protobob_brake(bool then_menu) {
  protobob::release_all();
  drive_wait_until_us = 0; // no ENABLE left waiting
  drive_wait_warn_us = 0;
  drive_ask(rammp::DriveRequest::DISABLE);
  base_command(rammp::BaseAction::ENGAGE_BRAKES);
  if (!protobob_brake_asked) {
    protobob_brake_sent_us = esp_timer_get_time(); // a second press is still the same ask
  }
  protobob_brake_asked = true;
  protobob_brake_then_menu = protobob_brake_then_menu || then_menu;
  protobob_brake_resent_us = esp_timer_get_time();
  haptic_play(espp::Drv2605::Waveform::STRONG_CLICK, 1);
}

static void protobob_follow_state() {
  const auto state = mib_state();
  const bool driving = rtps_connected() && (state == rammp::MibSystemState::ENABLED ||
                                            state == rammp::MibSystemState::SHARED);
  const bool fresh = base_status_fresh();
  const bool released = fresh && base_status.brakes == rammp::BaseBrakes::RELEASED;
  const bool releasing = fresh && base_status.brakes == rammp::BaseBrakes::RELEASING;
  const bool locked = lv_subject_get_int(&locked_subject) != 0;
  if (driving) {
    drive_wait_until_us = 0; // an ENABLE that was waiting has its answer
    drive_wait_warn_us = 0;
  }
  if (locked && (released || driving)) {
    // The brakes are off, asked or not: the HMI has to say so.
    protobob_release_until_us = 0;
    protobob_brake_asked = false;
    protobob_brake_then_menu = false;
    lock_open();
    return;
  }
  // Brakes on (or a base that says nothing of them): Locked. Not on a stale status -- the
  // link going is not the brakes going on, and the screen says "no status" instead.
  if (!locked && fresh && !released && !releasing && !driving) {
    const bool asked = protobob_brake_asked;
    nav_menu_on_arrival = asked && protobob_brake_then_menu;
    protobob_brake_asked = false;
    protobob_brake_then_menu = false;
    set_locked(true);
    if (!asked) {
      entry_refused_show(kRefusedDriveStopped, kDriveRefusedShowMs); // the base's own doing
    }
    return;
  }
  if (locked && lock_waiting && protobob_release_until_us != 0 &&
      esp_timer_get_time() >= protobob_release_until_us) {
    // Asked, and the brakes never came off: say so (MibStatus.error_message says why).
    protobob_release_until_us = 0;
    lock_visual_rest();
    entry_refused_show(kRefusedDriveNotGranted, kDriveRefusedShowMs);
    refusal_feedback();
  }
}

// ENABLE on the ProtoBOB screen: the regular request, with its answer window.
static void protobob_enable() {
  if (!mcb_ready() || mib_state() != rammp::MibSystemState::IDLE) {
    refusal_feedback();
    return;
  }
  stick_wait_centre.store(true); // a stick already pushed does not drive until let go
  drive_request_enter();
}

// DRIVING tapped: driving stops, the brakes stay off (Active).
static void protobob_drive_off() {
  drive_wait_until_us = 0;
  drive_wait_warn_us = 0;
  drive_ask(rammp::DriveRequest::DISABLE);
}

static void protobob_open() {
  if (ui_ProtoBobScreen == nullptr) {
    protobob::Hooks hooks;
    hooks.enable = protobob_enable;
    hooks.drive_off = protobob_drive_off;
    hooks.brake = [] { protobob_brake(false); };
    hooks.publish_base_pose = rtps_comms_publish_base_pose;
    hooks.publish_seat_move = rtps_comms_publish_seat_move;
    hooks.refused = refusal_feedback;
    hooks.confirmed = [] { haptic_play(espp::Drv2605::Waveform::STRONG_CLICK, 1); };
    const protobob::Screen s = protobob::create(hooks);
    ui_ProtoBobScreen = s.screen;
    // The same shared readouts and chrome as the Drive screen's. The AT Dev look draws its
    // own top line and status card (top_bar and band are nullptr): its clock binds here, and
    // its link and state come in through protobob::Inputs.
    bind_status_panel(s.band);
    bind_rtps_label(s.top_bar);
    bind_clock_label(s.top_bar);
    if (s.clock != nullptr) {
      lv_label_bind_text(s.clock, &clock_subject, nullptr);
    }
    nav_attach_chrome(s.key, s.overlay, s.band);
    // as on the Drive screen: the key is all the stick can focus here, and a ring round it for
    // as long as someone drives is noise
    nav_ring_style(s.key, 0, 0);
    lv_subject_add_observer_obj(&speed_tenths_subject, speed_label_observer, s.speed_value,
                                nullptr);
    bind_drive_profile_button(s.mode_buttons[0], &kProfileLow);  // Slow
    bind_drive_profile_button(s.mode_buttons[1], &kProfileHigh); // Fast
    // No ErrorBanner here: it would cover DISABLE / BRAKE. Causes show on the page.
    lv_obj_add_event_cb(ui_ProtoBobScreen, screen_loaded_cb, LV_EVENT_SCREEN_LOADED, nullptr);
  }
  // Slow / Fast only (2026-12-04): a chair at NORMAL (the HMI's and the base's default) is asked
  // for Slow, so one of the two reads lit. Nothing is moving yet: the request goes out as it is.
  if (static_cast<rammp::DriveProfile>(lv_subject_get_int(&drive_profile_subject)) ==
      rammp::DriveProfile::NORMAL) {
    drive_profile_published.store(rammp::DriveProfile::LOW);
    drive_publish();
  }
  if (lv_screen_active() != ui_ProtoBobScreen) {
    lv_screen_load_anim(ui_ProtoBobScreen, LV_SCREEN_LOAD_ANIM_FADE_ON, kUnlockDissolveMs, 0,
                        false);
  }
}

// Why moves cannot start, for the page (nullptr: nothing to say). LVGL task.
static const char *protobob_blocked() {
  static char text[96];
  if (lv_subject_get_int(&estop_subject) != kEStopNone) {
    return "E-stop engaged";
  }
  if (!rtps_connected()) {
    return "No link to the base (RTPS)";
  }
  if (!base_status_fresh()) {
    return "No status from the base";
  }
  switch (mib_state()) {
  case rammp::MibSystemState::IDLE:
  case rammp::MibSystemState::ENABLED:
  case rammp::MibSystemState::SHARED:
    return nullptr;
  default:
    break;
  }
  const char *why = lv_subject_get_string(&error_text_subject);
  lv_snprintf(text, sizeof(text), "Base not ready: %s", why[0] != '\0' ? why : "see STATE");
  return text;
}

// What has just gone wrong, for the page, above everything else. LVGL task.
static const char *protobob_notice() {
  static char text[112];
  if (protobob_brake_asked &&
      esp_timer_get_time() - protobob_brake_sent_us > kProtoBobBrakeConfirmUs) {
    return "BRAKES NOT CONFIRMED by the base: still asking";
  }
  if (lv_subject_get_int(&entry_refused_subject) == kRefusedDriveNotGranted) {
    const char *why = lv_subject_get_string(&error_text_subject);
    lv_snprintf(text, sizeof(text), "Drive not granted%s%s", why[0] != '\0' ? ": " : "", why);
    return text;
  }
  return nullptr;
}

// LVGL task, every protobob::kTickMs: the seat status in, the base command repeats out, and
// with ProtoBOB on, the screens following the brakes and the screen's own refresh.
static void protobob_poll_cb(lv_timer_t *) {
  {
    std::lock_guard<std::mutex> lock(seat_status_rx_mutex);
    if (seat_status_rx_new) {
      seat_status = seat_status_rx;
      seat_status_us = seat_status_rx_us;
      seat_status_rx_new = false;
    }
  }
  base_command_send();
  if (!protobob_on) {
    return;
  }
  // An ENGAGE the base has not confirmed goes out again, every second, for as long as it takes.
  const int64_t now = esp_timer_get_time();
  if (protobob_brake_asked && now - protobob_brake_resent_us > kProtoBobBrakeConfirmUs) {
    protobob_brake_resent_us = now;
    base_command(rammp::BaseAction::ENGAGE_BRAKES);
  }
  protobob_follow_state();
  nav_update_stick_gate();
  if (ui_ProtoBobScreen == nullptr) {
    return;
  }
  const auto state = mib_state();
  const bool up = lv_screen_active() == ui_ProtoBobScreen && nav_menu_open == nullptr &&
                  lv_subject_get_int(&locked_subject) == 0;
  protobob::Inputs in;
  in.linked = rtps_connected();
  in.phase = rtps_connected() && (state == rammp::MibSystemState::ENABLED ||
                                  state == rammp::MibSystemState::SHARED)
                 ? protobob::Phase::Driving
                 : protobob::Phase::Active;
  in.blocked = protobob_blocked();
  in.notice = protobob_notice();
  in.can_move = up && in.blocked == nullptr && !protobob_brake_asked &&
                state == rammp::MibSystemState::IDLE &&
                base_status.brakes == rammp::BaseBrakes::RELEASED;
  in.seat_while_driving = seat_while_driving;
  in.can_seat = in.can_move || (seat_while_driving && in.phase == protobob::Phase::Driving && up &&
                                in.blocked == nullptr && !protobob_brake_asked &&
                                base_status.brakes == rammp::BaseBrakes::RELEASED);
  in.stick_moved = stick_off_centre.load();
  if (!in.can_move && in.blocked == nullptr && protobob_brake_asked) {
    in.blocked = "Braking";
  }
  in.base_fresh = base_status_fresh();
  in.base = &base_status;
  in.seat_fresh = seat_status_us != 0 && now - seat_status_us < kSeatStatusStaleUs;
  in.seat = &seat_status;
  protobob::tick(in);
}

// The Skunk Works tile: on / off, only while locked (the screen in use does not change
// under someone driving).
static void protobob_tile_subtitle(lv_obj_t *tile) {
  lv_label_set_text(ui_comp_get_child(tile, UI_COMP_SLOTTILE_SLOTBOX_SLOTSUBTITLE),
                    protobob_on ? "ON: brakes, poses, seat on the drive screen"
                                : "OFF: tap to use the test drive screen");
}
// Skunk Works > Release brakes / Engage brakes (2026-12-08, Jon): regular joystick driving
// with ProtoBOB off. The base reports ERROR "BRAKES ON" while its brakes are on, so the
// regular unlock (which asks for ENABLE) is refused until something releases them; until now
// only ProtoBOB's unlock hold or the console could.
// Release: the BaseCommand ProtoBOB's unlock hold sends, only while locked (not driving) and
// with the same checks (protobob_ready: link, fresh base status, no e-stop, MIB idle or that
// ERROR). The base still decides, and says why in MibStatus if it refuses. Then unlock and
// drive as usual.
// Engage: always: DISABLE, then ENGAGE_BRAKES (with ProtoBOB on, its own BRAKE, which also
// confirms and resends).
static void action_release_brakes() {
  if (lv_subject_get_int(&locked_subject) == 0 || !protobob_ready()) {
    refusal_feedback();
    return;
  }
  base_command(rammp::BaseAction::RELEASE_BRAKES);
  haptic_play(espp::Drv2605::Waveform::STRONG_CLICK, 1);
  static espp::Logger brake_logger({.tag = "brakes", .level = espp::Logger::Verbosity::INFO});
  brake_logger.info("Skunk Works: release brakes");
}
static void action_engage_brakes() {
  if (protobob_on) {
    protobob_brake(false);
  } else {
    drive_wait_until_us = 0; // no ENABLE left waiting
    drive_wait_warn_us = 0;
    drive_ask(rammp::DriveRequest::DISABLE);
    base_command(rammp::BaseAction::ENGAGE_BRAKES);
    haptic_play(espp::Drv2605::Waveform::STRONG_CLICK, 1);
  }
  static espp::Logger brake_logger({.tag = "brakes", .level = espp::Logger::Verbosity::INFO});
  brake_logger.info("Skunk Works: engage brakes");
}

static void action_protobob() {
  if (lv_subject_get_int(&locked_subject) == 0) {
    refusal_feedback();
    return;
  }
  protobob_on = !protobob_on;
  storage_write(kProtoBobFile, protobob_on ? "1\n" : "0\n");
  drive_hint_refresh();
  for (int i = 0; i < action_button_count; i++) {
    if (!base_poses_up && i == ACTION_PROTOBOB) {
      protobob_tile_subtitle(action_buttons[i]);
    }
  }
  static espp::Logger pb_logger({.tag = "protobob", .level = espp::Logger::Verbosity::INFO});
  pb_logger.info("ProtoBOB {}", protobob_on ? "on" : "off");
}

static void protobob_load() {
  std::ifstream in(storage_path(kProtoBobFile));
  int v = 0;
  protobob_on = (in >> v) && v == 1;
  std::ifstream sd(storage_path(kSeatDriveFile));
  int w = 1;
  seat_while_driving = !((sd >> w) && w == 0); // on unless switched off
}

// Skunk Works > Seat while driving: on / off, only while locked, like ProtoBOB's own tile.
// On: the ProtoBOB seat page works while driving (and a seat move going on when Drive starts
// keeps going). Off: the seat moves only while not driving (the screen of 2026-12-03).
static void seat_drive_tile_subtitle(lv_obj_t *tile) {
  lv_label_set_text(ui_comp_get_child(tile, UI_COMP_SLOTTILE_SLOTBOX_SLOTSUBTITLE),
                    seat_while_driving ? "ON: the seat moves while driving"
                                       : "OFF: the seat moves only when not driving");
}
static void action_seat_while_driving() {
  if (lv_subject_get_int(&locked_subject) == 0) {
    refusal_feedback();
    return;
  }
  seat_while_driving = !seat_while_driving;
  storage_write(kSeatDriveFile, seat_while_driving ? "1\n" : "0\n");
  for (int i = 0; i < action_button_count; i++) {
    if (!base_poses_up && i == ACTION_SEAT_WHILE_DRIVING) {
      seat_drive_tile_subtitle(action_buttons[i]);
    }
  }
  static espp::Logger sd_logger({.tag = "protobob", .level = espp::Logger::Verbosity::INFO});
  sd_logger.info("seat while driving {}", seat_while_driving ? "on" : "off");
}

/////////////////////////////////////////////////////////////////////////////
// DiagnosticsScreen: live readings from the MCB
//
// Opened from the DIAGNOSTICS settings row, left by pulling and holding. One
// row per entry in RAMMP_DIAG_TABLE (messages/joystick_message.hpp): short label, label,
// and up to three readings, each under its unit. The MCB publishes them all on
// rammp::kMcbDiagnostics every rammp::kDiagPeriod; they land in
// diag_value (subjects, set under the LVGL lock by the RTPS handler in
// app_main) and the rows observe them.
//
// DiagnosticsFreqLabel shows how fast they are arriving ("2.0 Hz - Live").
// Once nothing has arrived for rammp::kDiagTimeout - or nothing ever has -
// every row's text and the label turn red and blink: readings the MCB stopped
// sending must not sit there looking current.
//
// The red comes through LV_STATE_USER_1. The labels' text colours are themed
// for DEFAULT and FOCUSED, and a style on a higher state outranks both without
// touching anything the theme manager re-applies on a theme change.
//
// Built on demand like the settings and actions screens (see "Screens built
// on demand").
/////////////////////////////////////////////////////////////////////////////

static_assert(rammp::kDiagFields == 3, "the DiagnosticComponent has exactly three readings");

// Each reading's container, units label and value label in the component.
struct DiagFieldIds {
  int container;
  int units;
  int value;
};
static constexpr DiagFieldIds kDiagFieldIds[rammp::kDiagFields] = {
    {UI_COMP_DIAGROW_CELL1, UI_COMP_DIAGROW_CELL1_UNIT1, UI_COMP_DIAGROW_CELL1_VALUE1},
    {UI_COMP_DIAGROW_CELL2, UI_COMP_DIAGROW_CELL2_UNIT2, UI_COMP_DIAGROW_CELL2_VALUE2},
    {UI_COMP_DIAGROW_CELL3, UI_COMP_DIAGROW_CELL3_UNIT3, UI_COMP_DIAGROW_CELL3_VALUE3},
};

// Readings, raw, [table row][reading]; kValueUnknown until the MCB sends one.
// Static: the rows' observers point at them, and they keep updating with no
// screen up.
static lv_subject_t diag_value[rammp::kDiagCount][rammp::kDiagFields];
static lv_subject_t diag_stale_subject; // 1 = nothing within rammp::kDiagTimeout, or ever
static lv_subject_t diag_rate_subject;  // arrival rate, tenths of a Hz

// Which reading a value observer shows; static so an observer can point at it.
struct DiagField {
  uint8_t item;
  uint8_t field;
};
static DiagField diag_fields[rammp::kDiagCount][rammp::kDiagFields];

static lv_obj_t *diag_rows[rammp::kDiagCount];
static int diag_row_count; // rows on screen; 0 while it is not up
static int diag_cursor;    // which row the joystick is on
static lv_group_t *diag_group = nullptr;

static constexpr lv_style_selector_t kDiagStale = static_cast<lv_style_selector_t>(LV_PART_MAIN) |
                                                  static_cast<lv_style_selector_t>(LV_STATE_USER_1);
static constexpr uint32_t kDiagStaleColour = 0xFF5050; // the self test's FAIL red

// Keeps diag_stale_subject and diag_rate_subject current. LVGL task, from
// rtps_poll_cb: staleness has to be polled - nothing happens when a sample
// fails to arrive.
static void diag_poll() {
  const RtpsDiagStats stats = rtps_comms_diag_stats();
  const bool stale =
      stats.last_us == 0 ||
      esp_timer_get_time() - stats.last_us >
          std::chrono::duration_cast<std::chrono::microseconds>(rammp::kDiagTimeout).count();
  lv_subject_set_int(&diag_stale_subject, stale ? 1 : 0);
  lv_subject_set_int(&diag_rate_subject, stale ? 0 : stats.rate_tenths_hz);
}

// A reading, scaled by its decimals. stepper_format's StepperSpec carries the
// decimals; the rest of it does not apply here.
static void diag_value_observer(lv_observer_t *observer, lv_subject_t *subject) {
  const auto *field = static_cast<const DiagField *>(lv_observer_get_user_data(observer));
  lv_obj_t *label = lv_observer_get_target_obj(observer);
  const int32_t raw = lv_subject_get_int(subject);
  if (raw == kValueUnknown) {
    lv_label_set_text(label, "--");
    return;
  }
  const rammp::DiagSpec &spec = rammp::kDiagItems[field->item];
  const StepperSpec format{nullptr, nullptr, 0, 0, 0, spec.decimals[field->field], nullptr};
  char text[24];
  stepper_format(format, raw, text, sizeof(text));
  lv_label_set_text(label, text);
}

static lv_opa_t diag_blink_opa() {
  return lv_subject_get_int(&rtps_blink_subject) ? LV_OPA_COVER : LV_OPA_TRANSP;
}

// Every label under `obj` takes LV_STATE_USER_1 while stale, whose style is
// red text at the blink's opacity.
static void diag_mark_stale(lv_obj_t *obj, bool stale, lv_opa_t opa) {
  for (uint32_t i = 0; i < lv_obj_get_child_count(obj); i++) {
    lv_obj_t *child = lv_obj_get_child(obj, i);
    if (lv_obj_check_type(child, &lv_label_class)) {
      lv_obj_set_style_text_color(child, lv_color_hex(kDiagStaleColour), kDiagStale);
      lv_obj_set_style_text_opa(child, opa, kDiagStale);
      lv_obj_set_state(child, LV_STATE_USER_1, stale);
    }
    diag_mark_stale(child, stale, opa);
  }
}

// Bound to each row, on the stale and blink subjects both.
static void diag_row_stale_observer(lv_observer_t *observer, lv_subject_t *) {
  diag_mark_stale(lv_observer_get_target_obj(observer),
                  lv_subject_get_int(&diag_stale_subject) != 0, diag_blink_opa());
}

// DiagnosticsFreqLabel, on the rate, stale and blink subjects.
static void diag_freq_observer(lv_observer_t *observer, lv_subject_t *) {
  lv_obj_t *label = lv_observer_get_target_obj(observer);
  const bool stale = lv_subject_get_int(&diag_stale_subject) != 0;
  if (stale) {
    lv_label_set_text(label, "No data");
  } else {
    const int32_t rate = lv_subject_get_int(&diag_rate_subject);
    lv_label_set_text_fmt(label, "%d.%d Hz - Live", static_cast<int>(rate / 10),
                          static_cast<int>(rate % 10));
  }
  lv_obj_set_style_text_color(label, lv_color_hex(kDiagStaleColour), kDiagStale);
  lv_obj_set_style_text_opa(label, diag_blink_opa(), kDiagStale);
  lv_obj_set_state(label, LV_STATE_USER_1, stale);
}

// Clamped rather than wrapped, for the reason in grid_key_cb.
static void diag_focus(int index) {
  if (diag_row_count == 0) {
    return;
  }
  diag_cursor = std::clamp(index, 0, diag_row_count - 1);
  lv_group_focus_obj(diag_rows[diag_cursor]);
}

// Up/down walk the rows, which scrolls a long table into view.
static void diag_key_cb(lv_event_t *e) {
  switch (lv_event_get_key(e)) {
  case LV_KEY_UP:
    diag_focus(diag_cursor - 1);
    return;
  case LV_KEY_DOWN:
    if (diag_cursor + 1 >= diag_row_count) {
      nav_to_key(); // below the last row is the burger key
      return;
    }
    diag_focus(diag_cursor + 1);
    return;
  default:
    return;
  }
}

// Deleting a row takes its observers and events with it and drops it from
// diag_group; the theme manager forgets it too.
static void diag_rows_clear() {
  for (int i = 0; i < diag_row_count; i++) {
    lv_obj_delete(diag_rows[i]);
  }
  diag_row_count = 0;
  diag_cursor = 0;
}

// Builds the rows and shows the screen. LVGL task (a click).
static void diagnostics_open() {
  diagnostics_screen_ensure(); // built on demand: see "Screens built on demand"
  diag_rows_clear();
  const auto &specs = rammp::kDiagItems;
  for (uint8_t i = 0; i < rammp::kDiagCount; i++) {
    lv_obj_t *row = ui_DiagRow_create(ui_DiagnosticsFlexRows);
    diag_rows[diag_row_count++] = row;
    lv_label_set_text(ui_comp_get_child(row, UI_COMP_DIAGROW_DIAGHEAD_DIAGNAMES_DIAGSHORT),
                      specs[i].short_name);
    lv_label_set_text(ui_comp_get_child(row, UI_COMP_DIAGROW_DIAGHEAD_DIAGNAMES_DIAGLABEL),
                      specs[i].label);
    for (uint8_t f = 0; f < rammp::kDiagFields; f++) {
      if (specs[i].unit[f][0] == '\0') { // a reading this item does not have
        lv_obj_set_hidden(ui_comp_get_child(row, kDiagFieldIds[f].container), true);
        continue;
      }
      lv_label_set_text(ui_comp_get_child(row, kDiagFieldIds[f].units), specs[i].unit[f]);
      diag_fields[i][f] = {i, f};
      lv_subject_add_observer_obj(&diag_value[i][f], diag_value_observer,
                                  ui_comp_get_child(row, kDiagFieldIds[f].value),
                                  &diag_fields[i][f]);
    }
    lv_subject_add_observer_obj(&diag_stale_subject, diag_row_stale_observer, row, nullptr);
    lv_subject_add_observer_obj(&rtps_blink_subject, diag_row_stale_observer, row, nullptr);
    lv_group_add_obj(diag_group, row);
    lv_obj_add_event_cb(row, diag_key_cb, LV_EVENT_KEY, nullptr);
    lv_obj_add_event_cb(row, setting_focus_cb, LV_EVENT_FOCUSED, nullptr);
    lv_obj_add_event_cb(row, setting_focus_cb, LV_EVENT_DEFOCUSED, nullptr);
    // Exported in its focused preview state, like the actuator rows; the
    // focus callbacks are left as the only writers of LV_STATE_FOCUSED.
    set_focused_recursive(row, false);
    clear_click_focusable_recursive(row);
  }
  _ui_screen_change(&ui_DiagnosticsScreen, LV_SCREEN_LOAD_ANIM_NONE, 0, 0,
                    &ui_DiagnosticsScreen_screen_init);
}

/////////////////////////////////////////////////////////////////////////////
// The burger menu, and moving around with the joystick
//
// Spec V2 gives every screen but BootScreen the same chrome: a TopBar across
// the top, a DriveBand under it, a MenuKey in the bottom 162 px, and a
// MenuOverlay that exactly covers the 720x921 body between them and starts
// hidden. Tapping the key slides the overlay up over the body; the TopBar, the
// band and the key itself do not move, which is what the spec means by
// "sticky".
//
// The joystick reaches all of it. Every screen's focus group ends with that
// screen's burger key: push down past the last row (or key, or log line) and
// the key is focused; push up from it and you are back where you were. The
// stick button presses whatever is focused -- a row, a button, the key. In the
// open menu, up and down walk the rows, and left (or the key) closes it.
//
// The Drive screen is the exception, because there the stick drives: nothing
// on it takes focus but its key, which has no focus ring, so a short press of
// the stick button opens the menu and a hold still stops the chair
// (drive_exit_gesture). The button selects on RELEASE, and only for a press
// shorter than a hold's grace, so a hold never also clicks.
//
// What the cursor looks like: rows (menu, settings, diagnostics) go negative,
// the spec's own "selected"; buttons get a ring in the theme's focus colour,
// because on a button the negative already means pressed -- a drive mode
// filled is the one selected, and the key filled white is "menu open".
//
// Every screen carries its own instance of all four pieces of chrome, so
// nav_attach_chrome is called once per screen -- from app_main for the screens
// ui_init builds, and from the *_screen_ensure() functions for the ones built
// on demand.
//
// This lives in main.cpp rather than a ui_nav.cpp: every destination is a
// file-static here (the *_open functions, the focus groups, the PIN gate), and
// a header exporting all of them to one caller would be more coupling than the
// split removes.
/////////////////////////////////////////////////////////////////////////////

// The overlay sits over the body; sliding it clear of the screen bottom is the
// closed position. 921 px in 280 ms is the spec's transition.
static constexpr int32_t kMenuShownY = 195;
static constexpr int32_t kMenuHiddenY = 195 + 921;
static constexpr uint32_t kMenuSlideMs = 280;
// p21 "ROW PRESS": the row holds negative this long before anything moves.
static constexpr uint32_t kRowPressMs = 300;
// p21 "HOME BUTTON": a dissolve from any screen back to Drive.
static constexpr uint32_t kHomeFadeMs = 120;

// The eight destinations, in the order MenuOverlay draws them, and the child id
// of each row. Adding a row in SquareLine means a line in each of these two and
// a case in nav_go -- the row order is the menu order, nothing else encodes it.
enum NavDest {
  NAV_DRIVE, // "Drive": the Drive screen, or Locked (where it is asked for)
  NAV_SEAT,  // "Seat Functions"
  // The rest alphabetically.
  NAV_BENCH,    // "Bench", behind the PIN gate
  NAV_DIAG,     // "Diagnostics"
  NAV_JOYSTICK, // "Joystick", the test screen with CALIBRATE on it
  NAV_LOG,      // "Log"
  NAV_SKUNK,    // "Skunk Works"
  NAV_SETTINGS, // "UI Settings"
  NAV_DEST_COUNT,
};

static const uint32_t kNavRowIds[NAV_DEST_COUNT] = {
    UI_COMP_MENUOVERLAY_ROW1, UI_COMP_MENUOVERLAY_ROW2, UI_COMP_MENUOVERLAY_ROW3,
    UI_COMP_MENUOVERLAY_ROW4, UI_COMP_MENUOVERLAY_ROW5, UI_COMP_MENUOVERLAY_ROW6,
    UI_COMP_MENUOVERLAY_ROW7, UI_COMP_MENUOVERLAY_ROW8,
};

// Each screen's key and overlay, filled in as nav_attach_chrome wires them, so
// "the burger key on the screen that is up" is one lookup. The screens built on
// demand come and go, so an entry is emptied when its key is deleted.
struct NavChrome {
  lv_obj_t *screen;
  lv_obj_t *key;
  lv_obj_t *overlay;
};
static NavChrome nav_chrome[16];

static NavChrome *nav_chrome_of(const lv_obj_t *screen) {
  NavChrome *const end = std::end(nav_chrome);
  NavChrome *const found = std::find_if(std::begin(nav_chrome), end, [screen](const NavChrome &c) {
    return c.screen != nullptr && c.screen == screen;
  });
  return found != end ? found : nullptr;
}

static void nav_chrome_forget_cb(lv_event_t *e) {
  const lv_obj_t *key = lv_event_get_target_obj(e);
  std::replace_if(
      std::begin(nav_chrome), std::end(nav_chrome),
      [key](const NavChrome &c) { return c.key == key; }, NavChrome{});
}

// The group the screen underneath uses, so closing the menu can hand it back.
static lv_group_t *nav_screen_group = nullptr;

// A row picked and holding negative, waiting out kRowPressMs; and the row whose
// press the destination's own overlay replays on arrival, sliding away.
static lv_timer_t *nav_press_timer = nullptr;
static int nav_drop_row = -1;

// --- the look ------------------------------------------------------------------

// LVGL keeps a state on the object it was set on. The spec's negative (the
// styles negative() writes in the SquareLine build) is defined on every layer
// of a control -- ground, label, bars -- so the state has to reach all of them
// or the ground inverts under a label that does not, and the label vanishes.
static constexpr lv_state_t kMirroredStates = static_cast<lv_state_t>(
    static_cast<uint32_t>(LV_STATE_PRESSED) | static_cast<uint32_t>(LV_STATE_CHECKED) |
    static_cast<uint32_t>(LV_STATE_FOCUSED));

static void nav_mirror_to(lv_obj_t *obj, lv_state_t on) {
  for (uint32_t i = 0; i < lv_obj_get_child_count(obj); i++) {
    lv_obj_t *child = lv_obj_get_child(obj, i);
    lv_obj_remove_state(child, static_cast<lv_state_t>(kMirroredStates & ~on));
    lv_obj_add_state(child, on);
    nav_mirror_to(child, on);
  }
}

static void nav_mirror_cb(lv_event_t *e) {
  lv_obj_t *obj = lv_event_get_current_target_obj(e);
  nav_mirror_to(obj, static_cast<lv_state_t>(lv_obj_get_state(obj) & kMirroredStates));
}

static void nav_mirror_states(lv_obj_t *obj) {
  lv_obj_add_event_cb(obj, nav_mirror_cb, LV_EVENT_STATE_CHANGED, nullptr);
  nav_mirror_to(obj, static_cast<lv_state_t>(lv_obj_get_state(obj) & kMirroredStates));
}

// The joystick's cursor on a button: a second outline in the theme's text
// colour, a gap outside the button's own stroke. Not the theme's blue "focused"
// colour, which all but vanishes on black -- and the spec's rule is that no
// control uses colour to say it is chosen. Themeable, so it follows a day/night
// switch.
//
// Set for FOCUS_KEY as well as FOCUSED: a focus the keypad caused carries both,
// and LVGL ranks FOCUS_KEY above FOCUSED, so the default theme's own FOCUS_KEY
// outline -- two dim blue pixels -- would otherwise win over this one.
static void nav_ring_style(lv_obj_t *obj, int32_t width, int32_t pad) {
  for (lv_state_t state : {LV_STATE_FOCUSED, LV_STATE_FOCUS_KEY}) {
    const lv_style_selector_t sel =
        static_cast<lv_style_selector_t>(LV_PART_MAIN) | static_cast<lv_style_selector_t>(state);
    if (width > 0) {
      ui_object_set_themeable_style_property(obj, sel, LV_STYLE_OUTLINE_COLOR,
                                             _ui_theme_color_text);
      ui_object_set_themeable_style_property(obj, sel, LV_STYLE_OUTLINE_OPA, _ui_theme_alpha_text);
    }
    lv_obj_set_style_outline_width(obj, width, sel);
    lv_obj_set_style_outline_pad(obj, pad, sel);
  }
}

static void nav_focus_ring(lv_obj_t *obj) { nav_ring_style(obj, 4, 6); }

// The burger key spans the screen edge to edge, so an outside ring would be
// off-screen and an inside one on the key itself would be painted over by its
// Ground. The ring goes on the Ground, inset -- the Ground sees the key's
// focus through nav_mirror_states -- and the key's own outline is switched off.
static void nav_key_focus_ring(lv_obj_t *key) {
  nav_ring_style(key, 0, 0);
  lv_obj_t *ground = ui_comp_get_child(key, UI_COMP_MENUKEY_GROUND);
  nav_ring_style(ground, 4, -14);
  // With the menu open the key is CHECKED, which fills its ground with the text
  // colour -- and a ring in the text colour on that is invisible. Focused AND
  // checked, the ring takes the background colour instead. LVGL ranks a style
  // by its state bits, and FOCUSED|CHECKED outranks FOCUSED alone.
  const lv_style_selector_t open_and_focused = static_cast<lv_style_selector_t>(LV_PART_MAIN) |
                                               static_cast<lv_style_selector_t>(LV_STATE_FOCUSED) |
                                               static_cast<lv_style_selector_t>(LV_STATE_CHECKED);
  ui_object_set_themeable_style_property(ground, open_and_focused, LV_STYLE_OUTLINE_COLOR,
                                         _ui_theme_color_background);
  ui_object_set_themeable_style_property(ground, open_and_focused, LV_STYLE_OUTLINE_OPA,
                                         _ui_theme_alpha_background);
  lv_obj_set_style_outline_width(ground, 4, open_and_focused);
  lv_obj_set_style_outline_pad(ground, -14, open_and_focused);
}

// --- groups --------------------------------------------------------------------

// Makes `g` the joystick's group, with `screen`'s burger key appended as its
// last member. Removed and re-added every time rather than once, because the
// list screens rebuild their rows on every visit and the key has to stay after
// them for "down past the last row" to reach it.
static void nav_use_group(lv_group_t *g, const lv_obj_t *screen) {
  lv_group_set_wrap(g, false);
  if (NavChrome *c = nav_chrome_of(screen)) {
    lv_group_add_obj(g, c->key); // removes it from wherever it was first
  }
  nav_screen_group = g;
  lv_indev_set_group(joystick_indev, g);
}

// Down past the end of a list, grid or log: on to the burger key.
static void nav_to_key() {
  if (NavChrome *c = nav_chrome_of(lv_screen_active())) {
    lv_group_focus_obj(c->key);
  }
}

// Only the stick may drive, and only on the Drive screen with the menu shut:
// everywhere else the same stick is walking focus around, and a push meant for
// the next row must not also move the chair. The ADC task reads this and sends
// the MCB a centred stick whenever it is false.
static void nav_update_stick_gate() {
  // ProtoBOB: its screen drives only once ENABLE has been granted (Active: the stick
  // does nothing), on either page.
  const auto mib = static_cast<rammp::MibSystemState>(lv_subject_get_int(&mib_state_subject));
  const bool protobob_drives = ui_ProtoBobScreen != nullptr &&
                               lv_screen_active() == ui_ProtoBobScreen &&
                               (mib == rammp::MibSystemState::ENABLED ||
                                mib == rammp::MibSystemState::SHARED);
  stick_drives.store(lv_subject_get_int(&locked_subject) == 0 &&
                     (lv_screen_active() == ui_DriveScreen || protobob_drives) &&
                     nav_menu_open == nullptr);
  // The seat stick the same way, and only while the MIB would take manual seat
  // control (seat_ready: IDLE). Re-checked on every rtps_poll tick, so a MIB that
  // starts driving or faults cuts the seat stick within one tick.
  const bool seat = ui_SeatControlScreen != nullptr && lv_screen_active() == ui_SeatControlScreen &&
                    nav_menu_open == nullptr && seat_ready();
  stick_seat.store(seat ? seat_control_target : SeatStick::NONE);
}

// --- the menu ------------------------------------------------------------------

static void nav_menu_anim_cb(void *obj, int32_t y) {
  lv_obj_set_y(static_cast<lv_obj_t *>(obj), y);
}

static void nav_menu_hide_cb(lv_anim_t *a) {
  auto *overlay = static_cast<lv_obj_t *>(a->var);
  lv_obj_set_hidden(overlay, true);
  // A row replayed on arrival (nav_drop_row) goes back to resting once it is
  // out of sight, ready for the next time this overlay opens.
  for (uint32_t id : kNavRowIds) {
    lv_obj_remove_state(ui_comp_get_child(overlay, id), LV_STATE_CHECKED);
  }
}

static void nav_menu_slide(lv_obj_t *overlay, int32_t from, int32_t to, bool hide_after) {
  lv_anim_delete(overlay, nav_menu_anim_cb);
  // Instant unless UI Settings turns the slide on: straight to where the
  // slide would have ended, hidden if that is where it was going.
  if (lv_subject_get_int(&menu_slide_subject) == 0) {
    lv_obj_set_y(overlay, to);
    if (hide_after) {
      lv_anim_t done;
      lv_anim_init(&done);
      lv_anim_set_var(&done, overlay);
      nav_menu_hide_cb(&done);
    }
    return;
  }
  lv_obj_set_y(overlay, from);
  lv_anim_t a;
  lv_anim_init(&a);
  lv_anim_set_var(&a, overlay);
  lv_anim_set_exec_cb(&a, nav_menu_anim_cb);
  lv_anim_set_values(&a, from, to);
  lv_anim_set_duration(&a, kMenuSlideMs);
  lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
  if (hide_after) {
    lv_anim_set_completed_cb(&a, nav_menu_hide_cb);
  }
  lv_anim_start(&a);
}

static void nav_key_open_look(const lv_obj_t *screen, bool open) {
  if (NavChrome *c = nav_chrome_of(screen)) {
    lv_obj_set_state(c->key, LV_STATE_CHECKED, open);
  }
}

// Closes the menu over the screen that is up and gives the stick back to it,
// on the key the menu was opened from.
static void nav_close_menu() {
  if (nav_menu_open == nullptr) {
    return;
  }
  lv_obj_t *overlay = nav_menu_open;
  nav_menu_open = nullptr;
  if (nav_press_timer != nullptr) {
    lv_timer_delete(nav_press_timer);
    nav_press_timer = nullptr;
  }
  nav_key_open_look(lv_screen_active(), false);
  nav_menu_slide(overlay, lv_obj_get_y(overlay), kMenuHiddenY, true);
  lv_group_remove_all_objs(menu_group);
  if (nav_screen_group != nullptr) {
    nav_use_group(nav_screen_group, lv_screen_active());
    nav_to_key();
  }
  nav_update_stick_gate();
}

static void nav_open_menu(lv_obj_t *overlay) {
  if (nav_menu_open != nullptr) {
    return;
  }
  nav_menu_open = overlay;
  lv_obj_set_hidden(overlay, false);
  nav_menu_slide(overlay, kMenuHiddenY, kMenuShownY, false);
  nav_key_open_look(lv_screen_active(), true);

  // The rows belong to whichever overlay is up, so the group is rebuilt rather
  // than filled once: every screen has its own instance of all seven. The key
  // goes last, so down from the bottom row reaches it and a press closes.
  lv_group_remove_all_objs(menu_group);
  // The menu wraps: down from the burger key is the top row again, up from
  // the top row is the key. It is the one list short enough that going round
  // is quicker than going back.
  lv_group_set_wrap(menu_group, true);
  for (uint32_t id : kNavRowIds) {
    lv_group_add_obj(menu_group, ui_comp_get_child(overlay, id));
  }
  if (NavChrome *c = nav_chrome_of(lv_screen_active())) {
    lv_group_add_obj(menu_group, c->key);
  }
  lv_indev_set_group(joystick_indev, menu_group);
  lv_group_focus_obj(ui_comp_get_child(overlay, kNavRowIds[0]));
  nav_update_stick_gate();
}

// Where DRIVE in the band goes: the Drive screen while the chair is driving,
// the Locked screen -- where holding the stick button asks for it -- while it is not. Either way
// it is where the chair's state is, which is what "home" has to mean.
static void nav_home() {
  nav_close_menu();
  if (lv_subject_get_int(&locked_subject) != 0) {
    _ui_screen_change(&ui_LockedScreen, LV_SCREEN_LOAD_ANIM_FADE_ON, kHomeFadeMs, 0,
                      &ui_LockedScreen_screen_init);
  } else if (protobob_on) {
    protobob_open();
  } else {
    _ui_screen_change(&ui_DriveScreen, LV_SCREEN_LOAD_ANIM_FADE_ON, kHomeFadeMs, 0,
                      &ui_DriveScreen_screen_init);
  }
}

// Swaps the screen underneath. The overlay that was up belonged to the screen
// being left and goes with it; the destination's own overlay replays the drop
// (nav_drop_row, in screen_loaded_cb), which is the spec's "the screen
// underneath swaps to the destination, then the panel drops".
static void nav_go(NavDest dest) {
  const lv_obj_t *const before = lv_screen_active();
  if (nav_menu_open != nullptr) {
    lv_obj_set_hidden(nav_menu_open, true);
    for (uint32_t id : kNavRowIds) {
      lv_obj_remove_state(ui_comp_get_child(nav_menu_open, id), LV_STATE_CHECKED);
    }
    nav_key_open_look(lv_screen_active(), false);
    lv_group_remove_all_objs(menu_group);
    nav_menu_open = nullptr;
    nav_drop_row = dest;
  }
  switch (dest) {
  case NAV_DRIVE:
    // Where driving is: Drive while the chair drives, the Locked screen -- with
    // the hold that asks for it -- while it does not.
    if (lv_subject_get_int(&locked_subject) != 0) {
      _ui_screen_change(&ui_LockedScreen, LV_SCREEN_LOAD_ANIM_NONE, 0, 0,
                        &ui_LockedScreen_screen_init);
    } else if (protobob_on) {
      protobob_open();
    } else {
      _ui_screen_change(&ui_DriveScreen, LV_SCREEN_LOAD_ANIM_NONE, 0, 0,
                        &ui_DriveScreen_screen_init);
    }
    break;
  case NAV_SEAT:
    _ui_screen_change(&ui_SeatScreen, LV_SCREEN_LOAD_ANIM_NONE, 0, 0, &ui_SeatScreen_screen_init);
    break;
  case NAV_SKUNK:
    actions_open();
    break;
  case NAV_LOG:
    _ui_screen_change(&ui_LogScreen, LV_SCREEN_LOAD_ANIM_NONE, 0, 0, &ui_LogScreen_screen_init);
    break;
  case NAV_DIAG:
    diagnostics_open();
    break;
  case NAV_BENCH:
    // The PIN gate, not the motors: passing it is what opens the actuator page.
    _ui_screen_change(&ui_BenchGateScreen, LV_SCREEN_LOAD_ANIM_NONE, 0, 0,
                      &ui_BenchGateScreen_screen_init);
    break;
  case NAV_SETTINGS:
    setting_page_open(0);
    break;
  case NAV_JOYSTICK:
    _ui_screen_change(&ui_JoystickScreen, LV_SCREEN_LOAD_ANIM_NONE, 0, 0,
                      &ui_JoystickScreen_screen_init);
    break;
  case NAV_DEST_COUNT:
    break;
  }
  // A row picked on its own screen (UI Settings from UI Settings): LVGL skips
  // a load of the screen already up, so SCREEN_LOADED never comes, and the
  // stick would be left on the menu's group -- emptied above -- with nothing
  // to focus until another screen loaded. Arrive by hand instead.
  // Filled by name, not by position, so reordering the menu cannot shift it.
  lv_obj_t *dest_screens[NAV_DEST_COUNT] = {};
  dest_screens[NAV_DRIVE] =
      lv_subject_get_int(&locked_subject) != 0 ? ui_LockedScreen : ui_DriveScreen;
  dest_screens[NAV_SEAT] = ui_SeatScreen;
  dest_screens[NAV_BENCH] = ui_BenchGateScreen;
  dest_screens[NAV_DIAG] = ui_DiagnosticsScreen;
  dest_screens[NAV_JOYSTICK] = ui_JoystickScreen;
  dest_screens[NAV_LOG] = ui_LogScreen;
  dest_screens[NAV_SKUNK] = ui_SkunkWorksScreen;
  dest_screens[NAV_SETTINGS] = ui_SettingsScreen;
  if (dest < NAV_DEST_COUNT && dest_screens[dest] == before && lv_screen_active() == before) {
    nav_arrive(before);
  }
  nav_update_stick_gate();
}

static void nav_press_done_cb(lv_timer_t *t) {
  nav_press_timer = nullptr; // repeat count 1: LVGL deletes it after this
  nav_go(static_cast<NavDest>(reinterpret_cast<intptr_t>(lv_timer_get_user_data(t))));
}

// A row picked, by touch or by the stick button: it turns negative and holds
// kRowPressMs, then the screen underneath changes.
static void nav_row_cb(lv_event_t *e) {
  if (nav_press_timer != nullptr) {
    return; // one pick at a time
  }
  // Seat Functions needs the MCB, as the old seat page did: refused on the
  // spot rather than opening a screen whose every button would be refused in
  // turn.
  const auto dest = static_cast<NavDest>(reinterpret_cast<intptr_t>(lv_event_get_user_data(e)));
  if (dest == NAV_SEAT && !mcb_ready()) {
    // Refused where it was picked: the menu stays up, the row stays greyed,
    // and the reason is waiting on the banner underneath once it closes.
    refusal_feedback();
    entry_refused_show(kRefusedSeat, kDriveRefusedShowMs);
    return;
  }
  // Drive the same way, while there is a drive to ask for: driving already,
  // the row only goes back to the Drive screen.
  if (dest == NAV_DRIVE && lv_subject_get_int(&locked_subject) != 0 && !mcb_ready()) {
    refusal_feedback();
    entry_refused_show(kRefusedDriveMenu, kDriveRefusedShowMs);
    return;
  }
  lv_obj_add_state(lv_event_get_target_obj(e), LV_STATE_CHECKED);
  nav_press_timer = lv_timer_create(nav_press_done_cb, kRowPressMs, lv_event_get_user_data(e));
  lv_timer_set_repeat_count(nav_press_timer, 1);
}

// The key toggles; user_data is the overlay on the same screen.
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
  // ProtoBOB: the menu leads off this screen, and nothing may stay powered behind it --
  // the brakes go on first, and the menu opens over the Locked screen once they are.
  if (ui_ProtoBobScreen != nullptr && lv_screen_active() == ui_ProtoBobScreen &&
      lv_subject_get_int(&locked_subject) == 0) {
    protobob_brake(true);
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

// Push assist's requests, on the rtps poll's 250 ms tick: the Skunk Works tile's
// answer window, the exit's, and the inputs push assist refused. Defined here, with
// the menu it may open.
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

// The stick on a menu row. The keypad indev hands arrows to the focused object
// rather than moving the group, so the walk is done here. Right is "go", like
// the chevron says; left closes, like the key.
static void nav_row_key_cb(lv_event_t *e) {
  lv_obj_t *row = lv_event_get_target_obj(e);
  switch (lv_event_get_key(e)) {
  case LV_KEY_UP:
    lv_group_focus_prev(lv_obj_get_group(row));
    return;
  case LV_KEY_DOWN:
    lv_group_focus_next(lv_obj_get_group(row));
    return;
  case LV_KEY_RIGHT:
    lv_obj_send_event(row, LV_EVENT_CLICKED, nullptr);
    return;
  case LV_KEY_LEFT:
  case LV_KEY_ESC:
    nav_close_menu();
    return;
  default:
    return;
  }
}

// The stick on the burger key. It is always last in its group: up goes back
// to whatever is above; down goes on only in the open menu, which wraps round
// to its top row (a screen's own group does not wrap, so there it stays put).
static void nav_key_key_cb(lv_event_t *e) {
  const uint32_t key = lv_event_get_key(e);
  lv_group_t *g = lv_obj_get_group(lv_event_get_target_obj(e));
  if (key == LV_KEY_UP || key == LV_KEY_LEFT) {
    lv_group_focus_prev(g);
  } else if (key == LV_KEY_DOWN || key == LV_KEY_RIGHT) {
    lv_group_focus_next(g);
  }
}

// A plain button in a screen's group (Calibrate): down to the
// next member -- in practice, the key.
static void nav_button_key_cb(lv_event_t *e) {
  const uint32_t key = lv_event_get_key(e);
  lv_group_t *g = lv_obj_get_group(lv_event_get_target_obj(e));
  if (key == LV_KEY_DOWN || key == LV_KEY_RIGHT) {
    lv_group_focus_next(g);
  } else if (key == LV_KEY_UP || key == LV_KEY_LEFT) {
    lv_group_focus_prev(g);
  }
}

// A button that sits in a screen's focus group: ringed when the cursor is on
// it, inverted when pressed, and walkable with the stick.
static void nav_focusable_button(lv_obj_t *button) {
  nav_focus_ring(button);
  nav_mirror_states(button);
  lv_obj_add_event_cb(button, nav_button_key_cb, LV_EVENT_KEY, nullptr);
}

static void nav_band_cb(lv_event_t *) {
  // The push assist screen is left only through the MIB (nav_key_cb).
  if (mib_mode() == rammp::MibSystemState::PUSH_ASSIST) {
    refusal_feedback();
    return;
  }
  nav_home();
}

// Only the outermost object of a composite stays clickable, so the whole of it
// is the hit target rather than whichever child happens to be under the finger.
//
// All the way down, not one level: LVGL hit-tests the DEEPEST clickable object
// under the point, and lv_obj_create() makes every container clickable. The
// burger key is a Ground holding three Bars, and the three bars are what a
// finger actually lands on -- clearing only Ground left the key dead in the
// middle, which is the whole of it anyone aims at.
static void nav_clear_clickable(lv_obj_t *obj) {
  for (uint32_t i = 0; i < lv_obj_get_child_count(obj); i++) {
    lv_obj_t *child = lv_obj_get_child(obj, i);
    lv_obj_set_clickable(child, false);
    nav_clear_clickable(child);
  }
}

static void nav_claim_clicks(lv_obj_t *obj) {
  clear_click_focusable_recursive(obj);
  nav_clear_clickable(obj);
  lv_obj_set_clickable(obj, true);
}

// One screen's chrome. `band` is the DriveBand whose DRIVE cell goes home.
static void nav_attach_chrome(lv_obj_t *key, lv_obj_t *overlay, lv_obj_t *band) {
  lv_obj_t *screen = lv_obj_get_screen(key);
  // This screen's slot if it had one (a screen rebuilt on demand), else the
  // first free one.
  NavChrome *const slot =
      std::find_if(std::begin(nav_chrome), std::end(nav_chrome), [screen](const NavChrome &c) {
        return c.screen == nullptr || c.screen == screen;
      });
  if (slot != std::end(nav_chrome)) {
    *slot = {screen, key, overlay};
  }
  lv_obj_add_event_cb(key, nav_chrome_forget_cb, LV_EVENT_DELETE, nullptr);

  keep_overlay_fill(overlay);
  nav_claim_clicks(key);
  nav_mirror_states(key);
  // Not on the Drive screen: there the key is the only thing that ever holds
  // focus, and a ring round it for as long as someone drives is noise.
  if (screen != ui_DriveScreen) {
    nav_key_focus_ring(key);
  } else {
    nav_ring_style(key, 0, 0); // not even the theme's
  }
  lv_obj_add_event_cb(key, nav_key_cb, LV_EVENT_CLICKED, overlay);
  lv_obj_add_event_cb(key, nav_key_key_cb, LV_EVENT_KEY, nullptr);

  for (int i = 0; i < NAV_DEST_COUNT; i++) {
    lv_obj_t *row = ui_comp_get_child(overlay, kNavRowIds[i]);
    nav_claim_clicks(row);
    // Exported in its focused preview state; the group is left as the only
    // writer of LV_STATE_FOCUSED, and the mirror carries it to the labels.
    set_focused_recursive(row, false);
    nav_mirror_states(row);
    nav_ring_style(row, 0, 0); // the row's negative is its cursor; no outline
    lv_obj_add_event_cb(row, nav_row_cb, LV_EVENT_CLICKED,
                        reinterpret_cast<void *>(static_cast<intptr_t>(i)));
    lv_obj_add_event_cb(row, nav_row_key_cb, LV_EVENT_KEY, nullptr);
  }
  // Drive and Seat Functions grey while the MCB could not act on them, the same
  // test and the same look as the MCB tiles on Skunk Works -- still walkable,
  // so the cursor never sticks on one, and refused by nav_row_cb if picked.
  for (NavDest gated : {NAV_DRIVE, NAV_SEAT}) {
    lv_obj_t *row = ui_comp_get_child(overlay, kNavRowIds[gated]);
    lv_obj_set_style_opa(row, LV_OPA_40, kActionUnavailableStyle);
    for (lv_subject_t *subject : {&estop_subject, &rtps_link_subject, &mib_state_subject}) {
      lv_subject_add_observer_obj(subject, action_ready_observer, row, nullptr);
    }
  }

  if (band != nullptr) {
    nav_claim_clicks(ui_comp_get_child(band, UI_COMP_DRIVEBAND_DRIVECELL));
    lv_obj_add_event_cb(ui_comp_get_child(band, UI_COMP_DRIVEBAND_DRIVECELL), nav_band_cb,
                        LV_EVENT_CLICKED, nullptr);
  }
}

// Hands the joystick to the screen being shown and puts the cursor at its top.
// Called on load; closing the menu restores the group without this reset.
static void nav_enter_screen(const lv_obj_t *screen) {
  if (screen == ui_SeatScreen) {
    // Back from SeatControlScreen: on Seat or Swivel, whichever opened it.
    seat_buttons_grid.row = seat_control_returning ? 2 : 0;
    seat_buttons_grid.col =
        seat_control_returning && seat_control_target == SeatStick::SWIVEL ? 1 : 0;
    seat_control_returning = false;
    seat_show_buttons_page();
  } else if (ui_SeatControlScreen != nullptr && screen == ui_SeatControlScreen) {
    // The back button is the only thing the cursor ever holds: the stick is
    // moving the seat, and its arrows land on a button with no key handler, so
    // they walk nothing. The stick button clicks it, which is "stop".
    nav_use_group(seat_control_group, screen);
    lv_group_focus_obj(ui_SeatControlBack);
  } else if (screen == ui_BenchGateScreen) {
    nav_use_group(rd_group, screen);
    rd_focus(0);
  } else if (screen == ui_SettingsScreen) {
    nav_use_group(setting_group, screen);
    setting_focus(0);
  } else if (screen == ui_SkunkWorksScreen) {
    nav_use_group(actions_group, screen);
    action_focus(0);
  } else if (screen == ui_DiagnosticsScreen) {
    nav_use_group(diag_group, screen);
    diag_focus(0);
  } else if (screen == ui_LogScreen && log_view_group() != nullptr) {
    nav_use_group(log_view_group(), screen);
    log_view_on_load();
  } else {
    // The screens with at most a button or two of their own share one group,
    // refilled for whichever is up.
    lv_group_remove_all_objs(joystick_group);
    if (screen == ui_JoystickScreen) {
      lv_group_add_obj(joystick_group, ui_CalibrateButton);
    }
    nav_use_group(joystick_group, screen);
  }
}

// Replays the row press on the destination's own overlay: shown where the old
// one was, the picked row negative, then slid away over the new screen.
static void nav_drop_menu(const lv_obj_t *screen) {
  const int row = nav_drop_row;
  nav_drop_row = -1;
  NavChrome *c = nav_chrome_of(screen);
  if (row < 0 || c == nullptr) {
    return;
  }
  lv_obj_set_hidden(c->overlay, false);
  lv_obj_add_state(ui_comp_get_child(c->overlay, kNavRowIds[row]), LV_STATE_CHECKED);
  nav_menu_slide(c->overlay, kMenuShownY, kMenuHiddenY, true);
}

// The active screen, by name. Only the remote UI asks, but the table is worth
// having in one place: a screen missing from it reports "?" rather than lying.
static const char *active_screen_name() {
  const lv_obj_t *screen = lv_screen_active();
  struct Named {
    lv_obj_t *const *obj;
    const char *name;
  };
  static const Named kScreens[] = {
      {&ui_BootScreen, "BootScreen"},
      {&ui_LockedScreen, "LockedScreen"},
      {&ui_DriveScreen, "DriveScreen"},
      {&ui_SeatScreen, "SeatScreen"},
      {&ui_JoystickScreen, "JoystickScreen"},
      {&ui_BenchGateScreen, "BenchGateScreen"},
      {&ui_BenchMotorsScreen, "BenchMotorsScreen"},
      {&ui_LogScreen, "LogScreen"},
      {&ui_UpdateScreen, "UpdateScreen"},
      {&ui_SettingsScreen, "SettingsScreen"},
      {&ui_SkunkWorksScreen, "SkunkWorksScreen"},
      {&ui_DiagnosticsScreen, "DiagnosticsScreen"},
      {&ui_SeatControlScreen, "SeatControlScreen"},
      {&ui_ProtoBobScreen, "ProtoBobScreen"},
  };
  const Named *const found = std::find_if(std::begin(kScreens), std::end(kScreens),
                                          [screen](const Named &e) { return *e.obj == screen; });
  return found != std::end(kScreens) ? found->name : "?";
}

static void screen_loaded_cb(lv_event_t *e) { nav_arrive(lv_event_get_target_obj(e)); }

// Everything that happens when a screen comes up: on SCREEN_LOADED, or by
// hand from nav_go when the destination was already the screen up.
static void nav_arrive(const lv_obj_t *screen) {
  // The overlay that was up belonged to the screen being left. It was closed on
  // the way out, but a screen reached any other way (the unlock timer, a
  // completed hold) has to leave the menu behind too.
  nav_menu_open = nullptr;
  nav_enter_screen(screen);
  nav_drop_menu(screen);
  // The burger key on Drive asked the MIB to stop, and it has: the menu the
  // key was pressed for, over the Locked screen that came up.
  if (nav_menu_on_arrival) {
    nav_menu_on_arrival = false;
    if (NavChrome *c = nav_chrome_of(screen)) {
      nav_open_menu(c->overlay);
    }
  }
  nav_update_stick_gate();
  // The PIN is asked again on every visit rather than latching once per boot.
  if (screen == ui_BenchGateScreen) {
    rd_pin_reset();
  }
}

// Direct-mode flush. LVGL renders into the DPI panel's own frame buffers, so
// px_map is already a frame buffer and esp_lcd_panel_draw_bitmap takes its
// no-copy branch: it writes the cache back, sets cur_fb_index, and returns,
// instead of copying 1.8 MB.
//
// That branch is not self-synchronising: it fires on_color_trans_done
// SYNCHRONOUSLY (esp_lcd_panel_dpi.c), which the BSP wires to
// lv_display_flush_ready, so disp->flushing clears before this function even
// returns. The actual buffer swap only lands when the DSI DMA re-arms at the
// end of the current frame. present_frame() blocks until it does. Blocking here
// is what gates the renderer: LVGL is single-threaded and cannot start the next
// refresh while flush_cb is on the stack, so by the time this returns the DMA
// is scanning the frame we just queued and the other buffer is free to draw
// into. Costs up to one panel refresh period (~17 ms) per frame, during which
// the LVGL task holds lvgl_mutex.
//
// Ignoring `area` and flushing full-screen IS correct here: call_flush_cb passes
// the buffer START (not an offset), and refr_sync_areas already copies the
// previous frame's invalid areas forward, so both buffers stay coherent.
// ---------------------------------------------------------------------------
// Overdraw
//
// What a full-screen redraw costs is mostly content, not the frame buffer: the
// render benchmark (kFpsInstrument) measured 86 ms for a busy screen against
// 19.5 ms for an empty one. The biggest share of that content was fills
// nobody could see, which is what strip_screen_overdraw takes out.
// ---------------------------------------------------------------------------
static espp::Logger logger_overdraw({.tag = "overdraw", .level = espp::Logger::Verbosity::INFO});

// Overdraw: SquareLine gives every container an opaque background, so a page
// nested three deep repaints the same theme colour three times before anything
// visible lands on top. Measured on the old home pager with a full-screen
// redraw, those redundant fills were ~35 ms of an 86 ms frame -- three nested
// panels each filling the exact colour the screen had already painted.
//
// A fill is redundant when the object is a plain opaque rectangle in exactly
// the colour already on the screen behind it: same colour, no corner radius, no
// gradient and no background image. Clearing bg_opa then changes nothing that
// can be seen and removes the fill. Anything else is left alone.
//
// `behind` is the colour actually painted behind `obj`, threaded down the
// recursion rather than read back off the parent -- a parent whose own fill was
// just cleared still has its colour in its style, and reading that would stop
// the cascade after one level.
static bool color_eq(lv_color_t a, lv_color_t b) {
  return a.red == b.red && a.green == b.green && a.blue == b.blue;
}

static uint32_t strip_redundant_backgrounds(lv_obj_t *obj, lv_color_t behind) {
  uint32_t stripped = 0;
  lv_color_t painted = behind;
  // An overlay keeps its fill, subtree and all. The test below asks whether an
  // object paints what its ANCESTORS already painted, which is true of a
  // nested container and false of anything that covers a SIBLING: spec V2's
  // fault banner and burger menu are exactly the theme background, so their
  // fill reads as redundant -- and taking it away leaves them drawn on top of
  // the content they exist to hide, with the speed digits showing through the
  // fault text. Marked by kOverlayFlag where they are wired.
  if (lv_obj_has_flag(obj, kOverlayFlag)) {
    return 0;
  }
  if (lv_obj_get_style_bg_opa(obj, LV_PART_MAIN) == LV_OPA_COVER) {
    const lv_color_t own = lv_obj_get_style_bg_color(obj, LV_PART_MAIN);
    if (color_eq(own, behind) && lv_obj_get_style_radius(obj, LV_PART_MAIN) == 0 &&
        lv_obj_get_style_bg_grad_dir(obj, LV_PART_MAIN) == LV_GRAD_DIR_NONE &&
        lv_obj_get_style_bg_image_src(obj, LV_PART_MAIN) == nullptr) {
      lv_obj_set_style_bg_opa(obj, LV_OPA_TRANSP, LV_PART_MAIN);
      stripped = 1;
    } else {
      painted = own;
    }
  }
  for (uint32_t i = 0; i < lv_obj_get_child_count(obj); i++) {
    stripped += strip_redundant_backgrounds(lv_obj_get_child(obj, i), painted);
  }
  return stripped;
}

// The screen itself always keeps its fill: it is what the redundant children
// were duplicating, and something has to paint the background.
static uint32_t strip_screen_overdraw(const lv_obj_t *screen) {
  const lv_color_t base = lv_obj_get_style_bg_color(screen, LV_PART_MAIN);
  uint32_t stripped = 0;
  for (uint32_t i = 0; i < lv_obj_get_child_count(screen); i++) {
    stripped += strip_redundant_backgrounds(lv_obj_get_child(screen, i), base);
  }
  return stripped;
}

// Every screen ui_init built. Kept in one place so the boot pass and the
// theme-change pass cannot drift apart. The screens built on demand are
// nullptr while they do not exist, and skipped.
static void strip_all_overdraw() {
  const lv_obj_t *const screens[] = {ui_LockedScreen,    ui_DriveScreen,      ui_SeatScreen,
                                     ui_BenchGateScreen, ui_SettingsScreen,   ui_JoystickScreen,
                                     ui_LogScreen,       ui_SkunkWorksScreen, ui_DiagnosticsScreen,
                                     ui_UpdateScreen,    ui_BenchMotorsScreen};
  const uint32_t stripped =
      std::accumulate(std::begin(screens), std::end(screens), uint32_t{0},
                      [](uint32_t sum, const lv_obj_t *screen) {
                        return screen != nullptr ? sum + strip_screen_overdraw(screen) : sum;
                      });
  logger_overdraw.info("cleared {} redundant background fills", stripped);
}

/////////////////////////////////////////////////////////////////////////////
// Screens built on demand
//
// ui_init builds every screen at boot, and every widget lands in internal RAM
// - the DMA-capable pool the W5500's SPI bounce buffer is later allocated from,
// with no NULL check behind it. With the Settings and Skunk Works screens both
// resident that pool bottomed out at 415 B, after the board had already
// boot-looped on it. So these, and Diagnostics, are destroyed right after
// ui_init, built when opened, and destroyed again once left: at most one exists
// at a time, and none while RTPS starts.
//
// Everything the firmware hangs on one of them - DriveBand, TopBar and menu
// bindings, warning banner, load hooks - is redone by its *_ensure
// function each time it is built. All of it is object-bound, so it goes with
// the screen.
/////////////////////////////////////////////////////////////////////////////

// Deferred with lv_async_call: the SCREEN_UNLOADED event that asks for it is
// the screen's own, and an object is not deleted from inside its own event.
// Skipped if the screen was shown again in between.
static void settings_screen_destroy_cb(void *) {
  if (ui_SettingsScreen != nullptr && lv_screen_active() != ui_SettingsScreen) {
    ui_SettingsScreen_screen_destroy();
  }
}

static void setting_screen_unloaded_cb(lv_event_t *) {
  setting_rows_clear(); // rows first, so the press-flash timer forgets its button
  lv_async_call(settings_screen_destroy_cb, nullptr);
}

static void actions_screen_destroy_cb(void *) {
  if (ui_SkunkWorksScreen != nullptr && lv_screen_active() != ui_SkunkWorksScreen) {
    ui_SkunkWorksScreen_screen_destroy();
  }
}

static void actions_screen_unloaded_cb(lv_event_t *) {
  actions_clear();
  base_poses_up = false;
  lv_async_call(actions_screen_destroy_cb, nullptr);
}

static void settings_screen_ensure() {
  if (ui_SettingsScreen != nullptr) {
    return;
  }
  ui_SettingsScreen_screen_init();
  // Parameter1 is only the row template: setting_page_open builds the rows.
  // The component's own delete handler frees the child-index array it made.
  lv_obj_delete(ui_Parameter1);
  ui_Parameter1 = nullptr;
  bind_status_panel(ui_DriveBand7);
  bind_rtps_label(ui_TopBar8);
  bind_clock_label(ui_TopBar8);
  nav_attach_chrome(ui_MenuKey7, ui_MenuOverlay7, ui_DriveBand7);
  bind_to_drive_blocked_cause(ui_ErrorBanner6, setting_warning_observer);
  lv_subject_add_observer_obj(&setting_page_subject, setting_warning_observer, ui_ErrorBanner6,
                              nullptr);
  lv_obj_add_event_cb(ui_SettingsScreen, screen_loaded_cb, LV_EVENT_SCREEN_LOADED, nullptr);
  lv_obj_add_event_cb(ui_SettingsScreen, setting_screen_unloaded_cb, LV_EVENT_SCREEN_UNLOADED,
                      nullptr);
  strip_screen_overdraw(ui_SettingsScreen);
}

static void actions_screen_ensure() {
  if (ui_SkunkWorksScreen != nullptr) {
    return;
  }
  ui_SkunkWorksScreen_screen_init();
  // Everything in the flex panel but the title is a placeholder drawn in
  // SquareLine: actions_open builds one button per actions_spec.h entry.
  // Deleted without naming them, so adding or removing placeholders in
  // SquareLine needs no change here.
  for (int32_t i = static_cast<int32_t>(lv_obj_get_child_count(ui_GenericActionsFlexPanel)) - 1;
       i >= 0; i--) {
    lv_obj_t *child = lv_obj_get_child(ui_GenericActionsFlexPanel, i);
    if (child != ui_SkunkWorksTitle) {
      lv_obj_delete(child);
    }
  }
  bind_status_panel(ui_DriveBand8);
  bind_rtps_label(ui_TopBar9);
  bind_clock_label(ui_TopBar9);
  nav_attach_chrome(ui_MenuKey8, ui_MenuOverlay8, ui_DriveBand8);
  // Its ErrorBanner stays down: an action that needs the MCB greys out
  // instead (action_ready_observer), which keeps the local ones reachable.
  lv_obj_set_hidden(ui_ErrorBanner7, true);
  lv_obj_add_event_cb(ui_SkunkWorksScreen, screen_loaded_cb, LV_EVENT_SCREEN_LOADED, nullptr);
  lv_obj_add_event_cb(ui_SkunkWorksScreen, actions_screen_unloaded_cb, LV_EVENT_SCREEN_UNLOADED,
                      nullptr);
  strip_screen_overdraw(ui_SkunkWorksScreen);
}

static void diagnostics_screen_destroy_cb(void *) {
  if (ui_DiagnosticsScreen != nullptr && lv_screen_active() != ui_DiagnosticsScreen) {
    ui_DiagnosticsScreen_screen_destroy();
  }
}

static void diagnostics_screen_unloaded_cb(lv_event_t *) {
  diag_rows_clear();
  lv_async_call(diagnostics_screen_destroy_cb, nullptr);
}

static void diagnostics_screen_ensure() {
  if (ui_DiagnosticsScreen != nullptr) {
    return;
  }
  ui_DiagnosticsScreen_screen_init();
  // Everything in the rows panel is SquareLine's template: diagnostics_open
  // builds one row per RAMMP_DIAG_TABLE entry instead.
  for (int32_t i = static_cast<int32_t>(lv_obj_get_child_count(ui_DiagnosticsFlexRows)) - 1; i >= 0;
       i--) {
    lv_obj_delete(lv_obj_get_child(ui_DiagnosticsFlexRows, i));
  }
  bind_status_panel(ui_DriveBand9);
  bind_rtps_label(ui_TopBar10);
  bind_clock_label(ui_TopBar10);
  nav_attach_chrome(ui_MenuKey9, ui_MenuOverlay9, ui_DriveBand9);
  // The red, blinking readings are this screen's warning: the ErrorBanner
  // would cover exactly what someone opened the screen to look at.
  lv_obj_set_hidden(ui_ErrorBanner8, true);
  for (lv_subject_t *subject : {&diag_rate_subject, &diag_stale_subject, &rtps_blink_subject}) {
    lv_subject_add_observer_obj(subject, diag_freq_observer, ui_DiagnosticsFreqLabel, nullptr);
  }
  lv_obj_add_event_cb(ui_DiagnosticsScreen, screen_loaded_cb, LV_EVENT_SCREEN_LOADED, nullptr);
  lv_obj_add_event_cb(ui_DiagnosticsScreen, diagnostics_screen_unloaded_cb,
                      LV_EVENT_SCREEN_UNLOADED, nullptr);
  strip_screen_overdraw(ui_DiagnosticsScreen);
}

/////////////////////////////////////////////////////////////////////////////
// SeatControlScreen: the stick straight to the seat
//
// Seat and Swivel on the seat screen open it, and
// while it is up -- menu shut, MIB idle (nav_update_stick_gate) -- the ADC task
// sends the stick on that one's own XYTwist topic, rt/rammp/joystick/seat/xy_twist
// or rt/rammp/joystick/swivel/xy_twist, the way Drive sends it on
// rt/rammp/joystick/xy_twist (which stays centred here). The bars show what is
// sent. "<", or the stick button, goes back to the seat screen.
/////////////////////////////////////////////////////////////////////////////

static void seat_control_screen_destroy_cb(void *) {
  if (ui_SeatControlScreen != nullptr && lv_screen_active() != ui_SeatControlScreen) {
    ui_SeatControlScreen_screen_destroy();
  }
}

static void seat_control_screen_unloaded_cb(lv_event_t *) {
  lv_async_call(seat_control_screen_destroy_cb, nullptr);
}

static void seat_control_back_cb(lv_event_t *) {
  seat_control_returning = true;
  _ui_screen_change(&ui_SeatScreen, LV_SCREEN_LOAD_ANIM_NONE, 0, 0, &ui_SeatScreen_screen_init);
}

static void seat_control_screen_ensure() {
  if (ui_SeatControlScreen != nullptr) {
    return;
  }
  ui_SeatControlScreen_screen_init();
  bind_status_panel(ui_DriveBand13);
  bind_rtps_label(ui_TopBar13);
  bind_clock_label(ui_TopBar13);
  nav_attach_chrome(ui_MenuKey13, ui_MenuOverlay13, ui_DriveBand13);
  // The seat screen's banner: the link or the MCB lost. Losing either takes the
  // screen home anyway (drive_screen_follow_state), with the reason.
  bind_mcb_lost_panel(ui_ErrorBanner13);
  // The same calibrated stick the JoystickScreen draws, -100..+100.
  for (lv_obj_t *bar : {ui_SeatControlXBar, ui_SeatControlYBar, ui_SeatControlTwistBar}) {
    lv_bar_set_range(bar, -100, 100);
    lv_obj_remove_flag(bar, LV_OBJ_FLAG_CLICKABLE);
  }
  lv_bar_bind_value(ui_SeatControlXBar, &adc_x_subject);
  lv_bar_bind_value(ui_SeatControlYBar, &adc_y_subject);
  lv_bar_bind_value(ui_SeatControlTwistBar, &adc_twist_subject);
  nav_claim_clicks(ui_SeatControlBack);
  nav_focus_ring(ui_SeatControlBack);
  nav_mirror_states(ui_SeatControlBack);
  lv_obj_add_event_cb(ui_SeatControlBack, seat_control_back_cb, LV_EVENT_CLICKED, nullptr);
  lv_group_add_obj(seat_control_group, ui_SeatControlBack);
  lv_obj_add_event_cb(ui_SeatControlScreen, screen_loaded_cb, LV_EVENT_SCREEN_LOADED, nullptr);
  lv_obj_add_event_cb(ui_SeatControlScreen, seat_control_screen_unloaded_cb,
                      LV_EVENT_SCREEN_UNLOADED, nullptr);
  strip_screen_overdraw(ui_SeatControlScreen);
}

static void seat_control_open(SeatStick target) {
  // The MIB takes manual seat control only while idle, not while it drives: the
  // gate's own test, refused here rather than opening a screen that sends nothing.
  if (!seat_ready()) {
    refusal_feedback();
    return;
  }
  seat_control_target = target;
  seat_control_screen_ensure();
  const bool seat = target == SeatStick::SEAT;
  lv_label_set_text(ui_SeatControlTitle, seat ? "Seat" : "Swivel");
  lv_label_set_text(ui_SeatControlTopic, seat ? RAMMP_TOPIC_JOYSTICK_SEAT_XY_TWIST
                                              : RAMMP_TOPIC_JOYSTICK_SWIVEL_XY_TWIST);
  lv_label_set_text(ui_SeatControlHint, seat ? "Move the joystick to move the seat.\n"
                                               "Press the joystick button, or <, to stop."
                                             : "Move the joystick to turn the swivel.\n"
                                               "Press the joystick button, or <, to stop.");
  _ui_screen_change(&ui_SeatControlScreen, LV_SCREEN_LOAD_ANIM_NONE, 0, 0,
                    &ui_SeatControlScreen_screen_init);
}

static void direct_flush_cb(lv_display_t *disp, const lv_area_t * /*area*/, uint8_t *px_map) {
  if (!lv_display_flush_is_last(disp)) {
    lv_display_flush_ready(disp);
    return;
  }
  auto &tab5 = espp::M5StackTab5::get();
  // flush_ready itself arrives via the panel's on_color_trans_done; this call
  // additionally waits for the swap before letting LVGL render again.
  tab5.present_frame(px_map);
}

/////////////////////////////////////////////////////////////////////////////
// Screen flip (UI Settings "Flip screen")
//
// Turns the picture 180 degrees for a unit mounted upside down. LVGL keeps
// drawing upright; the P4's pixel-processing accelerator (PPA) turns the
// finished frame over on its way to the panel.
//
// Normally LVGL renders straight into the DSI panel's two frame buffers and a
// flush is just a swap (direct_flush_cb). Flipped, LVGL renders -- still in
// DIRECT mode, so it keeps redrawing only what changed -- into one PSRAM frame
// of its own, and each flush has the PPA rotate the whole frame into the panel
// buffer that is not on screen, then swaps to it at vsync exactly as the
// normal path does. So it stays tear-free, the frame buffer LVGL owns stays
// upright (screenshots, the remote UI), and flip off is the same zero-copy
// pipeline as before.
//
// Everything here is public API -- LVGL's buffer and read-callback calls,
// ESP-IDF's PPA driver and DPI frame buffers, the board's present_frame() --
// so neither LVGL nor the vendored board support is changed. The PPA driver
// writes the source back from the CPU cache and invalidates the target itself.
// Not the panel's own scan direction (MADCTL): on this DSI video-mode panel
// that garbles the picture.
//
// Touch turns with the picture: the touch input's read callback is wrapped to
// mirror the point while flipped.
/////////////////////////////////////////////////////////////////////////////

static uint8_t *panel_fb[2] = {nullptr, nullptr}; // the DSI panel's frame buffers
static size_t panel_fb_bytes = 0;
static int32_t panel_w = 0;
static int32_t panel_h = 0;
static uint8_t *flip_frame = nullptr; // LVGL's upright frame while flipped (PSRAM)
static ppa_client_handle_t flip_ppa = nullptr;
static int flip_back = 0; // which panel_fb the next rotated frame goes into
static std::atomic<bool> display_flipped{false};
static espp::Logger logger_nav({.tag = "nav", .level = espp::Logger::Verbosity::INFO});
static espp::Logger logger_flip({.tag = "flip", .level = espp::Logger::Verbosity::INFO});

static void flip_flush_cb(lv_display_t *disp, const lv_area_t *, uint8_t *px_map) {
  if (!lv_display_flush_is_last(disp)) {
    lv_display_flush_ready(disp);
    return;
  }
  uint8_t *target = panel_fb[flip_back];
  bool rotated = false;
  if (flip_ppa != nullptr) {
    ppa_srm_oper_config_t srm = {};
    srm.in.buffer = px_map;
    srm.in.pic_w = panel_w;
    srm.in.pic_h = panel_h;
    srm.in.block_w = panel_w;
    srm.in.block_h = panel_h;
    srm.in.srm_cm = PPA_SRM_COLOR_MODE_RGB565;
    srm.out.buffer = target;
    srm.out.buffer_size = panel_fb_bytes;
    srm.out.pic_w = panel_w;
    srm.out.pic_h = panel_h;
    srm.out.srm_cm = PPA_SRM_COLOR_MODE_RGB565;
    srm.rotation_angle = PPA_SRM_ROTATION_ANGLE_180;
    srm.scale_x = 1.0f;
    srm.scale_y = 1.0f;
    srm.mode = PPA_TRANS_MODE_BLOCKING;
    rotated = ppa_do_scale_rotate_mirror(flip_ppa, &srm) == ESP_OK;
  }
  if (!rotated) {
    // No PPA (or it refused): the same turn on the CPU, then out of the cache
    // so the DSI DMA reads what was written.
    const uint32_t stride = lv_draw_buf_width_to_stride(panel_w, LV_COLOR_FORMAT_RGB565);
    lv_draw_sw_rotate(px_map, target, panel_w, panel_h, stride, stride, LV_DISPLAY_ROTATION_180,
                      LV_COLOR_FORMAT_RGB565);
    esp_cache_msync(target, panel_fb_bytes, ESP_CACHE_MSYNC_FLAG_DIR_C2M);
  }
  // The same vsync-gated swap as direct_flush_cb; flush_ready arrives through
  // the panel's on_color_trans_done.
  espp::M5StackTab5::get().present_frame(target);
  flip_back ^= 1;
}

// Turns the picture over, or back. LVGL task, between frames (a settings step
// or the boot-time apply), so no flush is in flight.
static void set_display_flipped(bool on) {
  if (on == display_flipped.load() || panel_fb[0] == nullptr) {
    return; // nothing to change, or DIRECT mode never came up
  }
  lv_display_t *disp = lv_display_get_default();
  // In DIRECT double buffering LVGL's active buffer is the one it draws into
  // next -- the one NOT on screen. That is where the first frame of the new
  // mode has to go.
  const lv_draw_buf_t *active = lv_display_get_buf_active(disp);
  const int back = active != nullptr && active->data == panel_fb[1] ? 1 : 0;
  if (on) {
    if (flip_frame == nullptr) {
      flip_frame =
          static_cast<uint8_t *>(heap_caps_aligned_alloc(128, panel_fb_bytes, MALLOC_CAP_SPIRAM));
      if (flip_frame == nullptr) {
        logger_flip.error("no PSRAM for the flipped frame; staying upright");
        return;
      }
    }
    if (flip_ppa == nullptr) {
      ppa_client_config_t cfg = {};
      cfg.oper_type = PPA_OPERATION_SRM;
      if (ppa_register_client(&cfg, &flip_ppa) != ESP_OK) {
        flip_ppa = nullptr; // flip_flush_cb falls back to the CPU
        logger_flip.warn("no PPA client; the flip will rotate on the CPU");
      }
    }
    flip_back = back;
    lv_display_set_buffers(disp, flip_frame, nullptr, panel_fb_bytes,
                           LV_DISPLAY_RENDER_MODE_DIRECT);
    lv_display_set_flush_cb(disp, flip_flush_cb);
  } else {
    // Back to rendering straight into the panel: the one not on screen first.
    // flip_back is the next free one, so the other is showing.
    lv_display_set_buffers(disp, panel_fb[flip_back], panel_fb[flip_back ^ 1], panel_fb_bytes,
                           LV_DISPLAY_RENDER_MODE_DIRECT);
    lv_display_set_flush_cb(disp, direct_flush_cb);
  }
  display_flipped.store(on);
  // Everything, into the new buffers. Twice when turning back: DIRECT mode
  // copies the last frame's changed areas forward from the other panel buffer,
  // which still holds a rotated picture until LVGL has drawn into both once.
  lv_obj_invalidate(lv_screen_active());
  if (!on) {
    lv_timer_t *again =
        lv_timer_create([](lv_timer_t *) { lv_obj_invalidate(lv_screen_active()); }, 100, nullptr);
    lv_timer_set_repeat_count(again, 1);
  }
  logger_flip.info("screen {}", on ? "flipped 180 degrees" : "upright");
}

// The touch input's own read, kept so the wrapper can call it.
static lv_indev_read_cb_t touch_read_upright = nullptr;

// A finger landing on a greyed control (a stepper at its limit). LVGL finds
// the widget under the point but sends a DISABLED one no events at all, so
// this is the only place that hears the press -- and answers it with the
// refusal, like every other greyed control.
static void touch_refuse_disabled(const lv_indev_data_t *data) {
  static bool was_down = false;
  const bool down = data->state == LV_INDEV_STATE_PRESSED;
  if (down && !was_down) {
    lv_point_t point = data->point;
    lv_obj_t *hit = lv_indev_search_obj(lv_screen_active(), &point);
    if (hit != nullptr && lv_obj_has_state(hit, LV_STATE_DISABLED)) {
      refusal_feedback();
    }
  }
  was_down = down;
}

// Touch diagnostics (2026-12-08: the seat map's target jumped about and taps were lost on the
// chair). One line per touch down and up, and one for every jump of more than 80 px between two
// reads of the same touch: a finger cannot do that, so a JUMP line means the panel's readings
// are noisy (a second contact, electrical noise), not the screen's logic.
static espp::Logger logger_touch({.tag = "touch", .level = espp::Logger::Verbosity::INFO});
static void touch_trace(const lv_indev_data_t *data) {
  static bool was_down = false;
  static lv_point_t last{0, 0};
  static int64_t down_us = 0;
  static int jumps = 0;
  const bool down = data->state == LV_INDEV_STATE_PRESSED;
  if (down && !was_down) {
    down_us = esp_timer_get_time();
    jumps = 0;
    logger_touch.info("down at {}, {}", static_cast<int>(data->point.x), static_cast<int>(data->point.y));
  } else if (down) {
    const int dx = static_cast<int>(data->point.x - last.x), dy = static_cast<int>(data->point.y - last.y);
    if ((dx * dx + dy * dy > 80 * 80) && ++jumps <= 10) {
      logger_touch.warn("JUMP {}, {} -> {}, {}", static_cast<int>(last.x), static_cast<int>(last.y),
                        static_cast<int>(data->point.x), static_cast<int>(data->point.y));
    }
  } else if (was_down) {
    logger_touch.info("up after {} ms, {} jumps", static_cast<int>((esp_timer_get_time() - down_us) / 1000), jumps);
  }
  if (down) {
    last = data->point;
  }
  was_down = down;
}

static void touch_read_flip_aware(lv_indev_t *indev, lv_indev_data_t *data) {
  touch_read_upright(indev, data);
  if (display_flipped.load()) {
    data->point.x = panel_w - 1 - data->point.x;
    data->point.y = panel_h - 1 - data->point.y;
  }
  touch_trace(data);
  touch_refuse_disabled(data);
}

// Once the touch input exists: route its reads through the flip.
static void flip_wrap_touch(lv_indev_t *touch) {
  if (touch == nullptr || touch_read_upright != nullptr) {
    return;
  }
  touch_read_upright = lv_indev_get_read_cb(touch);
  if (touch_read_upright != nullptr) {
    lv_indev_set_read_cb(touch, touch_read_flip_aware);
  }
}

// DRV2605 haptic motor driver (the motor on the PCB's JST connector).
//
// The waveform is armed once here rather than per press: slots 0 and 1 each
// hold ALERT 1000MS (ROM effect 16, a one-second continuous buzz) so the two
// play back to back for kHapticBuzzDuration, and slot 2 holds END to terminate
// the sequence. Every later press is then just a START write and the chip runs
// the two seconds on its own — nothing blocks the LVGL task for the duration.
// The sequencer has 8 slots, and the last one used must hold the terminator.
//
// The bundled motor is an ERM; for an LRA swap MotorType::ERM -> LRA and
// Library::ERM_1 -> Library::LRA. ERM_1 is LIBRARY register value 2, i.e. TI's
// "Library B" (3 V rated ERM) — the enum names are offset by one from the
// datasheet's library numbering.
//
// The Tab5 internal bus runs at 1 MHz; the DRV2605 is fast-mode only (400 kHz
// max), so this device gets its own per-device clock rather than the bus rate.
static constexpr uint32_t kDrv2605SclSpeedHz = 400 * 1000;

static void init_haptic(espp::Logger &logger, espp::I2c &i2c) {
  std::error_code ec;
  // Function-local statics: both outlive this call, because haptic_play
  // reaches the driver (and the driver the device) for the rest of the run.
  static auto drv2605_i2c_device = i2c.add_device<uint8_t>(
      {
          .device_address = espp::Drv2605::DEFAULT_ADDRESS,
          .timeout_ms = static_cast<int>(i2c.config().timeout_ms),
          .scl_speed_hz = kDrv2605SclSpeedHz,
          .log_level = espp::Logger::Verbosity::WARN,
      },
      ec);
  if (!drv2605_i2c_device) {
    logger.error("Could not create DRV2605 I2C device: {}", ec.message());
    return;
  }

  static espp::Drv2605 drv2605({
      .device_address = espp::Drv2605::DEFAULT_ADDRESS,
      .write = espp::make_i2c_addressed_write(drv2605_i2c_device),
      .read_register = espp::make_i2c_addressed_read_register(drv2605_i2c_device),
      .motor_type = espp::Drv2605::MotorType::ERM,
      .auto_init = false,
      .log_level = espp::Logger::Verbosity::WARN,
  });

  if (!drv2605.initialize(ec)) {
    logger.error("DRV2605 init failed at {:#02x} ({}) — check wiring",
                 espp::Drv2605::DEFAULT_ADDRESS, ec.message());
    return;
  }
  if (!drv2605.select_library(espp::Drv2605::Library::ERM_1, ec)) {
    logger.error("DRV2605 select_library failed: {}", ec.message());
    return;
  }
  // No waveform is armed here: the sequencer slots are shared between the
  // HAPTIC TEST buzz and the unlock click, so haptic_play() writes them on
  // every play instead.

  // Only published once the library is selected, so a half-configured driver
  // can never be reached from the button.
  haptic = &drv2605;
  drv2605_read_register = espp::make_i2c_addressed_read_register(drv2605_i2c_device);
  logger.info("DRV2605 ready: HAPTIC TEST plays a {} ms buzz", kHapticBuzzDuration.count());
}

// DRV2605 registers the self test reads back (datasheet, register map).
static constexpr uint8_t kDrv2605RegStatus = 0x00; // DEVICE_ID[7:5] DIAG_RESULT[3] OT[1] OC[0]
static constexpr uint8_t kDrv2605RegGo = 0x0C;

static std::optional<uint8_t> drv2605_status() {
  uint8_t status = 0;
  if (!drv2605_read_register ||
      !drv2605_read_register(espp::Drv2605::DEFAULT_ADDRESS, kDrv2605RegStatus, &status, 1)) {
    return std::nullopt;
  }
  return status;
}

// Plays one click and waits for the chip to report it done: GO self-clears when
// the sequence has finished. That proves the I2C path, the sequencer and the
// output stage run end to end - not that a motor is attached. The chip's own
// actuator diagnostic would, but on the bench unit it reported DIAG_RESULT in
// open- and closed-loop mode alike, so it cannot be told apart from a missing
// motor and is not used (see hap.drv_play in selftest_spec.h).
static std::optional<bool> drv2605_play_click(std::string &detail) {
  if (!haptic || !drv2605_read_register) {
    detail = "DRV2605 not initialised";
    return std::nullopt;
  }
  if (!haptic_play(espp::Drv2605::Waveform::STRONG_CLICK, 1)) {
    detail = "could not start the click";
    return false;
  }
  const int64_t started = esp_timer_get_time();
  uint8_t go = 1;
  while ((go & 1) != 0 && esp_timer_get_time() - started < 1000 * 1000) {
    std::this_thread::sleep_for(10ms);
    if (!drv2605_read_register(espp::Drv2605::DEFAULT_ADDRESS, kDrv2605RegGo, &go, 1)) {
      detail = "GO read failed";
      return std::nullopt;
    }
  }
  if ((go & 1) != 0) {
    detail = "click never finished (GO stuck)";
    return false;
  }
  detail = fmt::format("finished in ~{} ms", (esp_timer_get_time() - started) / 1000);
  return true;
}

// DA7280 haptic driver bring-up test: read-only register probe, no driver
// class yet. Datasheet 7-bit slave address is 0x4A (its 0x94/0x95 values are
// the pre-shifted 8-bit write/read forms) — espp::I2c shifts internally, so
// the raw 7-bit address is passed here.
static constexpr uint8_t kDa7280Address = 0x4A;
static constexpr uint8_t kDa7280RegChipRev = 0x00;

static void test_da7280(espp::Logger &logger, espp::I2c &i2c,
                        const std::vector<uint8_t> &found_addresses) {
  bool found = std::find(found_addresses.begin(), found_addresses.end(), kDa7280Address) !=
               found_addresses.end();
  if (!found) {
    logger.warn("DA7280 not found at {:#02x} — check wiring", kDa7280Address);
    return;
  }
  uint8_t chip_rev = 0;
  if (!i2c.read_at_register(kDa7280Address, kDa7280RegChipRev, &chip_rev, 1)) {
    logger.error("DA7280 found at {:#02x} but CHIP_REV read failed", kDa7280Address);
    return;
  }
  logger.info("DA7280 CHIP_REV (reg {:#02x}) = {:#02x}", kDa7280RegChipRev, chip_rev);
}

// DA7280 driver functional test (SparkFun Qwiic Haptic Motor's bundled LRA
// electrical parameters). Exercises the driver's public API end to end:
//   1. Baseline smoke test (init + vibrate + stop)
//   2. Magnitude sweep across the DRO drive range
//   3. Acceleration mode: disabled, at high magnitudes (the "enabled at
//      high magnitude" case is invalid and is proven so at compile time
//      via static_assert, not exercised at runtime)
//   4. Rapid stop: enabled (snap stop) vs disabled (coast)
//   5. Frequency tracking: enabled vs disabled, with a fault-status peek
//   6. Custom Waveform Operation: SINE/SQUARE/TRIANGLE presets, then a raw
//      CUSTOM coefficient triple, then leaving the mode again
//
// Timing is deliberately generous: kDa7280DriveDuration is how long each
// vibration runs (long enough to unambiguously feel), kDa7280PauseDuration
// is silence between changes (long enough that "did it stop?" isn't a
// guess), and kDa7280StepPause gives time to read a step's header log
// before the first action in that step fires. These must be at namespace
// scope (not locals) since they're used as lambda default-argument values
// in test_da7280_functional() below.
static constexpr auto kDa7280DriveDuration = 750ms;
static constexpr auto kDa7280PauseDuration = 1500ms;
static constexpr auto kDa7280StepPause = 750ms;
static constexpr auto kDa7280FreqTrackDriveDuration = 1500ms;
static constexpr int kDa7280TotalTests = 15;

static void test_da7280_functional(espp::Logger &logger, espp::I2c &i2c) {
  std::error_code ec;
  auto da7280_i2c_device = i2c.add_device<uint8_t>(
      {
          .device_address = espp::Da7280::DEFAULT_ADDRESS,
          .timeout_ms = static_cast<int>(i2c.config().timeout_ms),
          .scl_speed_hz = i2c.config().clk_speed,
          .log_level = espp::Logger::Verbosity::WARN,
      },
      ec);
  if (!da7280_i2c_device) {
    logger.error("Could not create DA7280 I2C device: {}", ec.message());
    return;
  }

  espp::Da7280 da7280({
      .device_address = espp::Da7280::DEFAULT_ADDRESS,
      .motor_type = espp::Da7280::MotorType::LRA,
      .nominal_voltage = 2.106f,
      .abs_max_voltage = 2.26f,
      .max_current_ma = 165.4f,
      .impedance_ohms = 13.8f,
      .lra_freq_hz = 170.0f,
      .probe = espp::make_i2c_addressed_probe(da7280_i2c_device),
      .write = espp::make_i2c_addressed_write(da7280_i2c_device),
      .read_register = espp::make_i2c_addressed_read_register(da7280_i2c_device),
      .log_level = espp::Logger::Verbosity::INFO,
  });

  if (!da7280.initialize(ec)) {
    logger.error("DA7280 functional test: initialization failed: {}", ec.message());
    return;
  }

  // Every individual vibration is numbered [DA7280 TEST N/15] so a specific
  // failure (felt nothing, or an error) can be pinned to one line in the log
  // instead of just "somewhere in step 3". Status (IRQ_EVENT1/IRQ_STATUS1)
  // is checked after every test, not just the frequency-tracking ones, so
  // any future zero-output mystery has fault data attached instead of
  // needing a re-run to diagnose.
  // print_step_header draws a heavy divider (step boundary); run_test draws
  // a light divider (test boundary) before its own header line. Both print
  // raw via fmt::print (blank lines + dividers, no logger tag/timestamp
  // prefix) so the boundary is visually obvious when scrolling a busy log.
  auto print_step_header = [&](const char *text) {
    fmt::print("\n\n========================================\n");
    logger.info(text);
  };

  int test_index = 0;
  auto run_test = [&](const char *label, uint8_t magnitude,
                      std::chrono::milliseconds duration = kDa7280DriveDuration) {
    ++test_index;
    fmt::print("\n----------------------------------------\n");
    logger.info("[DA7280 TEST {:02}/{}] {}: vibrate({})", test_index, kDa7280TotalTests, label,
                magnitude);
    da7280.vibrate(magnitude, ec);
    if (ec) {
      logger.error("[DA7280 TEST {:02}/{}] vibrate failed: {}", test_index, kDa7280TotalTests,
                   ec.message());
    }
    std::this_thread::sleep_for(duration);
    da7280.check_faults(ec);
    da7280.stop(ec);
    std::this_thread::sleep_for(kDa7280PauseDuration);
  };

  // 1. Baseline smoke test
  print_step_header("[DA7280 1/6] Baseline");
  std::this_thread::sleep_for(kDa7280StepPause);
  run_test("Baseline", 25);

  // 2. Magnitude sweep (0-127 only: acceleration is enabled by default at
  // this point, and above 127 with acceleration enabled produces no output
  // at all rather than a clamped value - see vibrate()'s doc comment. The
  // 128-255 range is exercised deliberately in step 3, with acceleration
  // disabled.)
  print_step_header("[DA7280 2/6] Magnitude sweep");
  std::this_thread::sleep_for(kDa7280StepPause);
  for (uint8_t magnitude : {32, 64, 96, 127}) {
    run_test("Magnitude sweep", magnitude);
  }

  // 3. Acceleration mode: disabled, at 200/255 (should drive at full
  // strength, current/voltage-limited near 255 - see check_faults()'s
  // WARNING decode). The "enabled + >127" combination is NOT exercised
  // here at runtime: it's proven invalid at COMPILE time instead, by the
  // static_asserts right below using Da7280::is_valid_dro_magnitude(). If
  // magnitude 200/255 were paired with AccelerationEnabled=true in one of
  // those asserts, the build itself would fail with a clear message rather
  // than needing a hardware run + log read to discover the mistake.
  static_assert(espp::Da7280::is_valid_dro_magnitude(/*acceleration_enabled=*/false, 200),
                "sanity check: 200 is valid with acceleration disabled");
  static_assert(espp::Da7280::is_valid_dro_magnitude(/*acceleration_enabled=*/false, 255),
                "sanity check: 255 is valid with acceleration disabled");
  static_assert(!espp::Da7280::is_valid_dro_magnitude(/*acceleration_enabled=*/true, 200),
                "sanity check: 200 must be rejected with acceleration enabled");
  static_assert(!espp::Da7280::is_valid_dro_magnitude(/*acceleration_enabled=*/true, 255),
                "sanity check: 255 must be rejected with acceleration enabled");
  print_step_header("[DA7280 3/6] Acceleration mode: disabled, at 200/255");
  std::this_thread::sleep_for(kDa7280StepPause);
  da7280.set_acceleration_enabled(false, ec);
  std::this_thread::sleep_for(kDa7280PauseDuration);
  for (uint8_t magnitude : {200, 255}) {
    run_test("Accel disabled", magnitude);
  }
  da7280.set_acceleration_enabled(true, ec); // restore default

  // 4. Rapid stop: enabled should snap to a stop, disabled should coast.
  // Magnitude 100 (not 150): acceleration is still enabled at this point
  // (left that way at the end of step 3), so anything above 127 would
  // produce no output here too.
  print_step_header("[DA7280 4/6] Rapid stop: enabled (snap) then disabled (coast)");
  std::this_thread::sleep_for(kDa7280StepPause);
  da7280.set_rapid_stop_enabled(true, ec);
  run_test("Rapid stop enabled", 100);

  da7280.set_rapid_stop_enabled(false, ec);
  std::this_thread::sleep_for(kDa7280PauseDuration);
  run_test("Rapid stop disabled", 100);
  da7280.set_rapid_stop_enabled(true, ec); // restore default

  // 5. Frequency tracking: enabled then disabled. A restrained/blocked
  // motor can trip a spurious fault with tracking enabled; run_test's
  // fault-status log is how to actually see that instead of guessing from
  // silence.
  print_step_header(
      "[DA7280 5/6] Frequency tracking: enabled then disabled, checking fault status");
  std::this_thread::sleep_for(kDa7280StepPause);
  da7280.set_frequency_tracking_enabled(true, ec);
  run_test("Freq tracking enabled", 80, kDa7280FreqTrackDriveDuration);

  da7280.set_frequency_tracking_enabled(false, ec);
  std::this_thread::sleep_for(kDa7280PauseDuration);
  run_test("Freq tracking disabled", 80, kDa7280FreqTrackDriveDuration);
  da7280.set_frequency_tracking_enabled(true, ec); // restore default

  // 6. Custom Waveform Operation: SINE/SQUARE/TRIANGLE presets, then a raw
  // CUSTOM coefficient triple. enable_custom_waveform(true, ...) disables
  // acceleration/rapid-stop/amp-PID/frequency-tracking for us (required by
  // the chip for this mode) - we restore them ourselves at the end since
  // the driver won't do that automatically, see enable_custom_waveform()'s
  // doc comment. Magnitude 150 is safe here regardless: acceleration is
  // off for the whole step.
  print_step_header("[DA7280 6/6] Custom Waveform Operation: SINE, SQUARE, TRIANGLE, CUSTOM");
  std::this_thread::sleep_for(kDa7280StepPause);
  if (!da7280.enable_custom_waveform(true, ec)) {
    logger.error("[DA7280 6/6] enable_custom_waveform(true) failed: {}", ec.message());
  }

  da7280.set_wave_shape(espp::Da7280::WaveShape::SINE, ec);
  run_test("Custom waveform SINE", 150);

  da7280.set_wave_shape(espp::Da7280::WaveShape::SQUARE, ec);
  run_test("Custom waveform SQUARE", 150);

  da7280.set_wave_shape(espp::Da7280::WaveShape::TRIANGLE, ec);
  run_test("Custom waveform TRIANGLE", 150);

  // Arbitrary asymmetric shape: stays low, then jumps sharply near the end
  // of the quarter-period - clearly distinct from the three presets above.
  da7280.set_wave_coefficients(0x10, 0x30, 0xF8, ec);
  run_test("Custom waveform CUSTOM", 150);

  if (!da7280.enable_custom_waveform(false, ec)) {
    logger.error("[DA7280 6/6] enable_custom_waveform(false) failed: {}", ec.message());
  }
  // Restore the closed-loop defaults enable_custom_waveform(true) turned off
  da7280.set_acceleration_enabled(true, ec);
  da7280.set_rapid_stop_enabled(true, ec);
  da7280.set_frequency_tracking_enabled(true, ec);
  da7280.set_amp_pid_enabled(false, ec);

  logger.info("DA7280 functional test complete");
}

extern "C" void app_main(void) {
  // First, so the LogScreen has everything printed from here on - including
  // what the tasks started below print.
  log_capture_start();
  espp::Logger logger({.tag = "M5Stack Tab5 Example", .level = espp::Logger::Verbosity::INFO});
  logger.info("Starting example!");

  //! [m5stack tab5 example]
  espp::M5StackTab5 &tab5 = espp::M5StackTab5::get();
  logger.info("Running on M5Stack Tab5");

  // first let's get the internal i2c bus and probe for all devices on the bus
  logger.info("Probing internal I2C bus...");
  auto &i2c = tab5.internal_i2c();
  std::vector<uint8_t> found_addresses;
  // 0x08..0x77 only: the rest are reserved, and a glitched ACK there once put
  // 0x01 in this list, which the self test then reported as a lost device.
  for (uint8_t address = 0x08; address <= 0x77; address++) {
    if (i2c.probe_device(address)) {
      found_addresses.push_back(address);
    }
  }
  logger.info("Found devices at addresses: {::#02x}", found_addresses);

  // DRV2605 haptic motor driver, armed with the 1 s waveform the HAPTIC TEST
  // settings row plays (the button is wired up after ui_init() below).
  init_haptic(logger, i2c);

  // DA7280 haptic driver bring-up test (raw register read, no driver yet)
  test_da7280(logger, i2c, found_addresses);

  // DA7280 driver functional test (Da7280 driver class, DRO mode)
  test_da7280_functional(logger, i2c);

  // Initialize the IO expanders
  logger.info("Initializing IO expanders...");
  if (!tab5.initialize_io_expanders()) {
    logger.error("Failed to initialize IO expanders!");
    return;
  }

  // EXT5V_EN (0x43 P2) is asserted by the expander's default output mask; read it
  // back to confirm the M5-Bus / 2.54-10P / HY2.0-4P 5V rail is live
  auto ext_5v = tab5.get_io_expander_output(0x43, 2);
  logger.info("EXT_5V_EN: {}", ext_5v ? (*ext_5v ? "enabled" : "DISABLED") : "read failed");

  logger.info("Initializing lcd...");
  // initialize the LCD
  if (!tab5.initialize_lcd()) {
    logger.error("Failed to initialize LCD!");
    return;
  }

  // Query LCD controller
  const char *controller_name = tab5.get_display_controller_name();
  logger.info(controller_name);

  // initialize the display with full-screen draw buffers (the vendored BSP in
  // components/m5stack-tab5 allocates them in PSRAM)
  logger.info("Initializing display...");
  auto pixel_buffer_size = tab5.display_width() * tab5.display_height();
  if (!tab5.initialize_display(pixel_buffer_size)) {
    logger.error("Failed to initialize display!");
    return;
  }

  // Switch LVGL to DIRECT render mode over the panel's own frame buffers. The
  // BSP already handed those buffers to lv_display_set_buffers, but espp's
  // Display hardcodes RENDER_MODE_PARTIAL; DIRECT is what lets LVGL treat them
  // as real frame buffers (tracking dirty areas across both) so a flush is a
  // vsync-gated flip (see direct_flush_cb) rather than a copy. DIRECT requires
  // rotation 0, which is what this panel runs at.
  bool direct_render = false; // reported by the self test
  {
    void *fb0 = nullptr;
    void *fb1 = nullptr;
    esp_err_t fb_err = esp_lcd_dpi_panel_get_frame_buffer(tab5.lcd_panel_handle(), 2, &fb0, &fb1);
    const size_t fb_bytes = tab5.display_width() * tab5.display_height() * sizeof(uint16_t);
    // DIRECT mode renders into screen-sized frame buffers and direct_flush_cb
    // assumes the panel's native orientation, so it is incompatible with LVGL
    // software rotation. Assert here rather than depend on the
    // lv_display_set_rotation(ROTATION_0) call much further down.
    assert(lv_display_get_rotation(lv_display_get_default()) == LV_DISPLAY_ROTATION_0 &&
           "DIRECT render mode requires rotation 0");
    if (fb_err == ESP_OK && fb0 && fb1) {
      lv_display_set_buffers(lv_display_get_default(), fb0, fb1, fb_bytes,
                             LV_DISPLAY_RENDER_MODE_DIRECT);
      lv_display_set_flush_cb(lv_display_get_default(), direct_flush_cb);
      panel_fb[0] = static_cast<uint8_t *>(fb0);
      panel_fb[1] = static_cast<uint8_t *>(fb1);
      panel_fb_bytes = fb_bytes;
      panel_w = tab5.display_width();
      panel_h = tab5.display_height();
      direct_render = true;
      logger.info("LVGL rendering directly into the DSI frame buffers (DIRECT mode)");
    } else {
      logger.error("Could not get DPI frame buffers ({}); leaving BSP flush in place",
                   esp_err_to_name(fb_err));
    }
  }

  // run the LVGL refresh timer at 60 fps — the espp lv_conf.h compiles in a
  // 33 ms (30 fps) default period; the lv_task loop below already calls
  // lv_task_handler every 16 ms so it can keep up
  lv_timer_set_period(lv_display_get_refr_timer(lv_display_get_default()), 16);

  if (kFpsInstrument) {
    lv_display_add_event_cb(lv_display_get_default(), fps_render_start_cb, LV_EVENT_RENDER_START,
                            nullptr);
    lv_display_add_event_cb(lv_display_get_default(), fps_render_ready_cb, LV_EVENT_RENDER_READY,
                            nullptr);
    logger.info("FPS instrumentation enabled (stress={})", kFpsStress);
  }

  auto touch_callback = [&](const auto &touch) {
    // NOTE: since we're directly using the touchpad data, and not using the
    // TouchpadInput + LVGL, we'll need to ensure the touchpad data is
    // converted into proper screen coordinates instead of simply using the
    // raw values.
    static auto previous_touchpad_data = tab5.touchpad_convert(touch);
    auto touchpad_data = tab5.touchpad_convert(touch);
    if (touchpad_data != previous_touchpad_data) {
      logger.debug("Touch: {}", touchpad_data);
      previous_touchpad_data = touchpad_data;

      // play a click sound only on the press transition (release + re-touch
      // required before it plays again)
      static bool was_pressed = false;
      bool is_pressed = touchpad_data.num_touch_points > 0;
      if (is_pressed && !was_pressed) {
        play_click(tab5);
      }
      was_pressed = is_pressed;
    }
  };

  // make the filter we'll use for the IMU to compute the orientation
  static constexpr float angle_noise = 0.001f;
  static constexpr float rate_noise = 0.1f;
  static espp::KalmanFilter<2> kf;
  kf.set_process_noise(rate_noise);
  kf.set_measurement_noise(angle_noise);
  static constexpr float beta = 0.5f; // higher = more accelerometer, lower = more gyro
  static espp::MadgwickFilter f(beta);

  using Imu = espp::M5StackTab5::Imu;
  auto kalman_filter_fn = [](float dt, const Imu::Value &accel,
                             const Imu::Value &gyro) -> Imu::Value {
    // Apply Kalman filter
    float accelRoll = atan2(accel.y, accel.z);
    float accelPitch = atan2(-accel.x, sqrt(accel.y * accel.y + accel.z * accel.z));
    kf.predict({espp::deg_to_rad(gyro.x), espp::deg_to_rad(gyro.y)}, dt);
    kf.update({accelRoll, accelPitch});
    float roll, pitch;
    std::tie(roll, pitch) = kf.get_state();
    // return the computed orientation
    Imu::Value orientation{};
    orientation.roll = roll;
    orientation.pitch = pitch;
    orientation.yaw = 0.0f;
    return orientation;
  };

  auto madgwick_filter_fn = [](float dt, const Imu::Value &accel,
                               const Imu::Value &gyro) -> Imu::Value {
    // Apply Madgwick filter
    f.update(dt, accel.x, accel.y, accel.z, espp::deg_to_rad(gyro.x), espp::deg_to_rad(gyro.y),
             espp::deg_to_rad(gyro.z));
    float roll, pitch, yaw;
    f.get_euler(roll, pitch, yaw);
    // return the computed orientation
    Imu::Value orientation{};
    orientation.roll = espp::deg_to_rad(roll);
    orientation.pitch = espp::deg_to_rad(pitch);
    orientation.yaw = espp::deg_to_rad(yaw);
    return orientation;
  };

  logger.info("Initializing IMU...");
  // initialize the IMU
  if (!tab5.initialize_imu(kalman_filter_fn)) {
    logger.error("Failed to initialize IMU!");
    return;
  }

  // initialize the uSD card
  using SdCardConfig = espp::M5StackTab5::SdCardConfig;
  SdCardConfig sdcard_config{};
  if (!tab5.initialize_sdcard(sdcard_config)) {
    logger.warn("Failed to initialize uSD card, there may not be a uSD card inserted!");
  } else {
    uint32_t size_mb = 0;
    uint32_t free_mb = 0;
    if (tab5.get_sd_card_info(&size_mb, &free_mb)) {
      logger.info("uSD card size: {} MB, free space: {} MB", size_mb, free_mb);
    } else {
      logger.warn("Failed to get uSD card info");
    }
  }

  logger.info("Initializing RTC...");
  // initialize the RTC
  if (!tab5.initialize_rtc()) {
    logger.error("Failed to initialize RTC!");
    return;
  }

  auto current_time = std::tm{};
  if (!tab5.get_rtc_time(current_time)) {
    logger.error("Failed to get RTC time");
    return;
  }

  // The RTC holds the MCB's local time (see "TopBar clock"). One that lost
  // power reads a date long gone; the clock then shows --:-- until the MCB
  // sends the time.
  if (clock_plausible(current_time)) {
    clock_set(current_time);
    logger.info("RTC time {:%Y-%m-%d %H:%M:%S}", current_time);
  } else {
    logger.warn("RTC not set ({:%Y-%m-%d}); the clock waits for the MCB", current_time);
  }

  logger.info("Initializing battery management...");
  // initialize battery monitoring
  if (!tab5.initialize_battery_monitoring()) {
    logger.error("Failed to initialize battery monitoring!");
    return;
  }

  // enable charging
  tab5.set_charging_enabled(true);

  logger.info("Initializing sound...");
  // initialize the sound
  if (!tab5.initialize_audio()) {
    logger.error("Failed to initialize sound!");
    return;
  }

  // Brightness control with button
  logger.info("Initializing button...");
  auto button_callback = [&](const auto &state) {
    logger.info("Button state: {}", state.active);
    if (state.active) {
      brightness_step();
    }
  };
  if (!tab5.initialize_button(button_callback)) {
    logger.warn("Failed to initialize button");
  }

  logger.info("Setting up LVGL UI...");
  // set the background color to white
  lv_obj_t *bg = lv_obj_create(lv_screen_active());
  lv_obj_set_size(bg, tab5.display_width(), tab5.display_height());
  lv_obj_set_style_bg_color(bg, lv_color_make(255, 255, 255), 0);

  // add text in the center of the screen
  lv_obj_t *label = lv_label_create(lv_screen_active());
  static std::string label_text = "\n\n\n\nTouch the screen!";
  lv_label_set_text(label, label_text.c_str());
  lv_obj_align(label, LV_ALIGN_TOP_LEFT, 0, 0);
  lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_LEFT, 0);

  // Create style for line 0 (blue line, used for kalman filter)
  static lv_style_t style_line0;
  lv_style_init(&style_line0);
  lv_style_set_line_width(&style_line0, 8);
  lv_style_set_line_color(&style_line0, lv_palette_main(LV_PALETTE_BLUE));
  lv_style_set_line_rounded(&style_line0, true);

  // make a line for showing the direction of "down"
  lv_obj_t *line0 = lv_line_create(lv_screen_active());
  static lv_point_precise_t line_points0[] = {{0, 0},
                                              {tab5.display_width(), tab5.display_height()}};
  lv_line_set_points(line0, line_points0, 2);
  lv_obj_add_style(line0, &style_line0, 0);

  // Create style for line 1 (red line, used for madgwick filter)
  static lv_style_t style_line1;
  lv_style_init(&style_line1);
  lv_style_set_line_width(&style_line1, 8);
  lv_style_set_line_color(&style_line1, lv_palette_main(LV_PALETTE_RED));
  lv_style_set_line_rounded(&style_line1, true);

  // make a line for showing the direction of "down"
  lv_obj_t *line1 = lv_line_create(lv_screen_active());
  static lv_point_precise_t line_points1[] = {{0, 0},
                                              {tab5.display_width(), tab5.display_height()}};
  lv_line_set_points(line1, line_points1, 2);
  lv_obj_add_style(line1, &style_line1, 0);

  static auto rotate_display = [&]() {
    std::lock_guard<std::recursive_mutex> lock(lvgl_mutex);
    static auto rotation = LV_DISPLAY_ROTATION_0;
    rotation = static_cast<lv_display_rotation_t>((static_cast<int>(rotation) + 1) % 4);
    lv_display_t *disp = lv_display_get_default();
    lv_disp_set_rotation(disp, rotation);
    // update the size of the screen
    lv_obj_set_size(bg, tab5.rotated_display_width(), tab5.rotated_display_height());
  };

  // add a button in the top left which (when pressed) will rotate the display
  // through 0, 90, 180, 270 degrees
  lv_obj_t *btn = lv_btn_create(lv_screen_active());
  lv_obj_set_size(btn, 50, 50);
  lv_obj_align(btn, LV_ALIGN_TOP_LEFT, 0, 0);
  lv_obj_t *label_btn = lv_label_create(btn);
  lv_label_set_text(label_btn, LV_SYMBOL_REFRESH);
  // center the text in the button
  lv_obj_align(label_btn, LV_ALIGN_CENTER, 0, 0);
  lv_obj_add_event_cb(
      btn, [](auto event) { rotate_display(); }, LV_EVENT_PRESSED, nullptr);

  // disable scrolling on the screen (so that it doesn't behave weirdly when
  // rotated and drawing with your finger)
  lv_obj_set_scrollbar_mode(lv_screen_active(), LV_SCROLLBAR_MODE_OFF);
  lv_obj_set_scrollable(lv_screen_active(), false);

  // Load the SquareLine Studio UI. This creates every screen and makes
  // ui_BootScreen the active one; the demo widgets above stay on the (now
  // hidden) default screen. To go back to the demo screen at runtime, keep a
  // pointer to it (lv_screen_active() before this call) and lv_screen_load()
  // it again.
  logger.info("Loading SquareLine UI...");
  // The Tab5 panel is natively 720x1280 portrait, which is what the UI is drawn
  // for. DIRECT rendering needs rotation 0; Flip screen turns the picture in
  // the flush instead (set_display_flipped).
  lv_display_set_rotation(lv_display_get_default(), LV_DISPLAY_ROTATION_0);
  ui_init();
  // ui_init builds every screen, and this one is dead: the actuators are a
  // page of the SettingsScreen now (DEBUG ACTUATORS). Its widget tree sits in
  // internal RAM, and the W5500's SPI bounce buffer is allocated from the same
  // DMA-capable pool when RTPS starts - with the Skunk Works screen added
  // that pool ran dry and the board boot-looped (spi_master does not check the
  // allocation). Delete the screen in SquareLine and this line goes too: the
  // build fails on it, which is the reminder.
  ui_BenchMotorsScreen_screen_destroy();
  // Built on demand instead: see "Screens built on demand".
  ui_SettingsScreen_screen_destroy();
  ui_SkunkWorksScreen_screen_destroy();
  ui_DiagnosticsScreen_screen_destroy();
  ui_SeatControlScreen_screen_destroy();

  // Swap the boot logo from the export's embedded SVG to a pre-rasterised A8
  // mask (main/boot_logo.c). Done here rather than in the SquareLine project
  // because import_ui.ps1 mirrors components/ui/ with robocopy /MIR and would put the
  // SVG straight back on the next import.
  //
  // This is what lets LV_USE_SVG, LV_USE_THORVG and LV_USE_VECTOR_GRAPHIC all
  // stay off: this wordmark was the only vector asset in the project, and the
  // entire ThorVG engine was compiled in to draw it once at boot.
  //
  // The scale is deliberately left alone. The export draws this at
  // lv_image_set_scale(300) and LVGL scales about the image's centre pivot, so
  // boot_logo.c is rasterised at the size the SVG DECLARED (457x196) rather
  // than its on-screen size -- feed it a pre-scaled source and the logo lands
  // about 40 px from where it sits today.
  //
  // A8 carries no colour of its own, so the wordmark's white has to come from
  // image_recolor. That is the same convention the export already uses for the
  // other single-ink assets (the padlock, the arrows); it just never set one
  // here, because a vector image brought its own fill.
  lv_image_set_src(ui_Image3, &boot_logo);
  lv_obj_set_style_image_recolor(ui_Image3, lv_color_white(), LV_PART_MAIN);
  lv_obj_set_style_image_recolor_opa(ui_Image3, LV_OPA_COVER, LV_PART_MAIN);

  // Benchmark against a real screen rather than the boot screen, whose logo
  // otherwise dominates every measurement. Only with kFpsInstrument.
  if (kFpsInstrument) {
    lv_screen_load(ui_DriveScreen);
  }

  // Sample wheelchair dashboard mockup (static, no sensor wiring): builds its
  // own screen and swaps it in. Comment out to see the real telemetry UI
  // again; RTPS/ADC binding below is unaffected either way.
  // sample_ui_home_init();
  // lv_screen_load(sample_ui_home_screen);

  // Saved settings (settings.cpp). The theme goes on before anything is drawn
  // (the boot overdraw pass further down runs after it, as it must: a theme
  // switch re-adds the fills that pass removes). The backlight is applied as
  // its observer is added.
  settings_load();
  if (const uint8_t theme = settings_theme();
      theme != ui_theme_idx && (theme == UI_THEME_DEFAULT || theme == UI_THEME_DAY)) {
    ui_theme_set(theme);
  }
  lv_subject_init_int(&brightness_subject, settings_brightness());
  lv_subject_add_observer(&brightness_subject, brightness_observer, nullptr);
  // Theme: the row switches the UI's palette; rtps_poll_cb notices the switch
  // (however it was made) and saves it, and keeps this subject in step.
  lv_subject_init_int(&theme_subject, ui_theme_idx == UI_THEME_DAY ? 1 : 0);
  lv_subject_add_observer(
      &theme_subject,
      [](lv_observer_t *, lv_subject_t *subject) {
        const uint8_t want = lv_subject_get_int(subject) != 0 ? UI_THEME_DAY : UI_THEME_DEFAULT;
        if (ui_theme_idx != want) {
          ui_theme_set(want);
        }
      },
      nullptr);
  // The rest of UI Settings: each row's subject starts at its saved value, and
  // setting_store_observer applies it (on this first run too, which is what
  // puts a saved flip or stick mapping back at boot) and saves any change.
  for (const auto &[subject, param] : std::initializer_list<std::pair<lv_subject_t *, int>>{
           {&menu_slide_subject, SETTINGS_PARAM_MENU_SLIDE},
           {&flip_subject, SETTINGS_PARAM_FLIP},
           {&stick_sensitivity_subject, SETTINGS_PARAM_STICK_SENSITIVITY},
           {&stick_invert_x_subject, SETTINGS_PARAM_STICK_INVERT_X},
           {&stick_invert_y_subject, SETTINGS_PARAM_STICK_INVERT_Y},
           {&stick_swap_subject, SETTINGS_PARAM_STICK_SWAP},
           {&sounds_subject, SETTINGS_PARAM_SOUNDS},
           {&estop_pin_subject, SETTINGS_PARAM_ESTOP_PIN},
           {&estop_type_subject, SETTINGS_PARAM_ESTOP_TYPE},
           {&drive_start_subject, SETTINGS_PARAM_DRIVE_START},
       }) {
    lv_subject_init_int(subject, settings_get(param));
    lv_subject_add_observer(subject, setting_store_observer,
                            reinterpret_cast<void *>(static_cast<intptr_t>(param)));
  }
  brightness_save_timer = lv_timer_create(brightness_save_cb, kBrightnessSaveDelayMs, nullptr);
  lv_timer_pause(brightness_save_timer);

  // Bind the Settings-screen axis bars to the ADC subjects (observer pattern).
  // Bars show the calibrated joystick position as a percentage: -100..+100,
  // centered at 0; RTPS carries the same values as -1..+1 (see the ADC task).
  lv_subject_init_int(&adc_x_subject, 0);
  lv_subject_init_int(&adc_y_subject, 0);
  lv_subject_init_int(&adc_twist_subject, 0);
  lv_bar_set_range(ui_XAxisBar, -100, 100);
  lv_bar_set_range(ui_YAxisBar, -100, 100);
  lv_bar_set_range(ui_TwistBar, -100, 100);
  lv_bar_bind_value(ui_XAxisBar, &adc_x_subject);
  lv_bar_bind_value(ui_YAxisBar, &adc_y_subject);
  lv_bar_bind_value(ui_TwistBar, &adc_twist_subject);

  // MCB status labels. The joystick is a slave: until the MCB says otherwise
  // the chair is not accepting drive commands, so INACTIVE/OK is the honest
  // default. The export draws a green "ACTIVE", so the initial observer run
  // repaints it grey — that is the point, not a flicker to design away.
  // Locked at boot, which is the screen ui_init leaves up, so the first
  // observer run is a no-op rather than a visible flicker. Before the chrome
  // binds, because lv_subject_init_int memzeroes the subject and would take any
  // observer already on it with it.
  lv_subject_init_int(&locked_subject, 1);
  lv_subject_init_int(&mib_state_subject,
                      static_cast<int32_t>(rammp::MibSystemState::INITIALIZING));
  // Initialised before the panels bind, because their observers read it on the
  // first run. LINK_DOWN at boot is true and self-correcting: the poll timer
  // has the real answer a quarter second later.
  lv_subject_init_int(&rtps_link_subject, static_cast<int32_t>(RtpsLinkState::LINK_DOWN));
  lv_subject_init_int(&rtps_blink_subject, 1);
  // Engaged until the first poll says otherwise: not knowing is not "clear".
  lv_subject_init_int(&estop_subject, kEStopFault);
  lv_subject_init_int(&estop_latch_fresh_subject, 0);
  // empty = no override, so the labels start on the enum names
  lv_subject_init_string(&drive_text_subject, drive_text_buf, drive_text_prev_buf,
                         sizeof(drive_text_buf), "");
  lv_subject_init_string(&state_text_subject, state_text_buf, state_text_prev_buf,
                         sizeof(state_text_buf), "");
  lv_subject_init_int(&speed_tenths_subject, 0);
  lv_subject_init_string(&error_text_subject, error_text_buf, error_text_prev_buf,
                         sizeof(error_text_buf), "");
  lv_subject_init_string(&error_footer_subject, error_footer_buf, error_footer_prev_buf,
                         sizeof(error_footer_buf), "");
  // Every screen ui_init built, in the screen order of the header list above.
  // The three built on demand bind their own chrome in *_screen_ensure(), and
  // BenchMotorsScreen is destroyed a few lines after ui_init, so neither is
  // here. One list rather than three, because a screen whose band, TopBar and
  // chrome do not all get bound shows a frozen readout, and lining the three
  // calls up separately is how one gets forgotten.
  lv_subject_init_string(&clock_subject, clock_buf, clock_prev_buf, sizeof(clock_buf), "--:--");
  struct ScreenChrome {
    lv_obj_t *bar;
    lv_obj_t *band;
    lv_obj_t *key;
    lv_obj_t *overlay;
    bool band_goes_home;
  };
  const ScreenChrome kChrome[] = {
      // DRIVE goes "home", which while locked IS this screen; on it, the cell
      // only closes the menu. The unlock hold, or the menu's Drive row, is the way in.
      {ui_TopBar1, ui_DriveBand1, ui_MenuKey1, ui_MenuOverlay1, true},
      // DriveScreen too: DRIVE is how you back out of the menu without
      // picking a row, and it has to do that on the screen it goes back to.
      {ui_TopBar2, ui_DriveBand2, ui_MenuKey2, ui_MenuOverlay2, true},
      {ui_TopBar3, ui_DriveBand4, ui_MenuKey3, ui_MenuOverlay3, true},     // JoystickScreen
      {ui_TopBar4, ui_DriveBand3, ui_MenuKey4, ui_MenuOverlay4, true},     // SeatScreen
      {ui_TopBar5, ui_DriveBand11, ui_MenuKey11, ui_MenuOverlay11, true},  // BenchGateScreen
      {ui_TopBar6, ui_DriveBand5, ui_MenuKey6, ui_MenuOverlay6, true},     // LogScreen
      {ui_TopBar11, ui_DriveBand10, ui_MenuKey10, ui_MenuOverlay10, true}, // UpdateScreen
  };
  for (const ScreenChrome &c : kChrome) {
    bind_status_panel(c.band);
    bind_rtps_label(c.bar);
    bind_clock_label(c.bar);
    nav_attach_chrome(c.key, c.overlay, c.band_goes_home ? c.band : nullptr);
  }
  // The menu stays reachable while locked: Log, Diagnostics, UI Settings and
  // the bench tools are all useful with the chair not driving -- and without an
  // MCB at all. Locked still means nothing moves: the band reads LOCKED on every
  // screen and the stick only drives from Drive (stick_drives).
  clock_poll_cb(nullptr); // the RTC's time, when it had one, from the first frame
  lv_timer_create(clock_poll_cb, kClockPollMs, nullptr);
  lv_subject_add_observer_obj(&speed_tenths_subject, speed_label_observer, ui_SpeedValue, nullptr);
  lv_subject_init_int(&drive_profile_subject, static_cast<int32_t>(rammp::DriveProfile::NORMAL));
  bind_drive_profile_button(ui_ModeManual, &kProfileHigh);
  bind_drive_profile_button(ui_ModeAssist, &kProfileNormal);
  bind_drive_profile_button(ui_ModeAuto, &kProfileLow);
  lv_subject_add_observer(&drive_profile_subject, drive_mode_publish_observer, nullptr);
  // Before the panels that observe it. lv_subject_init_int memzeroes the subject,
  // taking any observer already on it with it, and bind_mcb_lost_panel below watches
  // this one so the drive screen can show a refused exit.
  lv_subject_init_int(&entry_refused_subject, 0);
  entry_refused_timer = lv_timer_create(entry_refused_timer_cb, kDriveRefusedShowMs, nullptr);
  lv_timer_pause(entry_refused_timer);

  bind_mcb_lost_panel(ui_ErrorBanner4); // DriveScreen
  bind_mcb_lost_panel(ui_ErrorBanner1); // SeatScreen
  // Initialised before the bind: the panel's observer reads it on its first
  // run. LockedScreen's banner, because a refused unlock is what it reports
  // (entry_refusal_poll).
  bind_entry_refused_panel(ui_ErrorBanner2); // LockedScreen
  // A refusal from the menu (Seat Functions, no MCB) can happen on any screen,
  // so the screens whose banner has no other job say it too. Diagnostics and
  // Skunk Works keep theirs down on purpose; Drive, Seat and Settings have
  // their own causes to show.
  bind_entry_refused_panel(ui_ErrorBanner5);  // LogScreen
  bind_entry_refused_panel(ui_ErrorBanner10); // JoystickScreen
  bind_entry_refused_panel(ui_ErrorBanner11); // BenchGateScreen
  bind_entry_refused_panel(ui_ErrorBanner9);  // UpdateScreen
  // Diagnostics readings, and whether they are live: before the poll timer
  // that keeps the latter current, and before any RTPS sample can land.
  for (auto &item : diag_value) {
    for (auto &reading : item) {
      lv_subject_init_int(&reading, kValueUnknown);
    }
  }
  lv_subject_init_int(&diag_stale_subject, 1);
  lv_subject_init_int(&diag_rate_subject, 0);
  lv_timer_create(rtps_poll_cb, kRtpsPollMs, nullptr);

  // Calibration on the JoystickScreen: holding Calibrate or the stick button
  // starts a run (calibrate_gesture), so the button is not handed to
  // joystick_cal as a tap-to-start -- only its label, which reads CANCEL during
  // a run. Its prompts blink on the RTPS indicator's phase, so this comes after
  // rtps_blink_subject is initialised.
  nav_focusable_button(ui_CalibrateButton);
  joystick_cal_init_ui({.screen = ui_JoystickScreen,
                        .button_label = ui_CalibrateButtonLabel,
                        .instructions = ui_JoystickHint,
                        .blink = &rtps_blink_subject,
                        .feedback = [] {
                          haptic_play(espp::Drv2605::Waveform::STRONG_CLICK, 1);
                          play_click(espp::M5StackTab5::get());
                        }});

  // GPIO48 test button. The count has a built-in binding; the tint the press
  // used to show went with the panel behind it, so the observer paints the
  // count's own text colour instead (torn down with the object).
  lv_subject_init_int(&button_count_subject, 0);
  lv_subject_init_int(&button_pressed_subject, 0);
  lv_label_bind_text(ui_ButtonCounter, &button_count_subject, "%d");
  lv_subject_add_observer_obj(&button_pressed_subject, gpio48_panel_observer, ui_ButtonCounter,
                              nullptr);

  // GPIO48, pulled up and shorted to ground on press (board-wide convention),
  // so active LOW. Constructed after the subjects are initialized, because the
  // interrupt task starts here and its callback writes them. The internal
  // pull-up is redundant against the external one but harmless.
  logger.info("Initializing GPIO48 test button...");
  static espp::Button gpio48_button({
      .name = "GPIO48 Button",
      .interrupt_config =
          {
              .gpio_num = 48,
              .callback = gpio48_button_callback,
              .active_level = espp::Button::ActiveLevel::LOW,
              .interrupt_type = espp::Button::InterruptType::ANY_EDGE,
              .pullup_enabled = true,
          },
      .task_config = {.name = "Button", .stack_size_bytes = 4 * 1024, .priority = 5},
  });

  // The e-stop switch (hmi_estop.hpp): after the GPIO48 button, so the GPIO interrupt
  // service is espp's to install, and before RTPS, so it is watching before anything
  // can drive. A failure leaves hmi_estop.is_active() true, which refuses driving.
  logger.info("Starting the e-stop...");
  hmi_estop.set_input(estop_input(static_cast<EStopPin>(settings_get(SETTINGS_PARAM_ESTOP_PIN)),
                                  static_cast<EStopType>(settings_get(SETTINGS_PARAM_ESTOP_TYPE))));
  if (!hmi_estop.start()) {
    logger.error("E-stop failed to start: driving stays refused");
  }

  // Joystick as an LVGL keypad input device, moving the cursor through each
  // screen's focus group. The read function runs on the LVGL task and drains the
  // latch the ADC task fills, so one flick of the stick = one PRESSED cycle =
  // one LV_EVENT_KEY. Touch keeps working; indevs coexist.
  logger.info("Adding joystick keypad input device...");
  static espp::KeypadInput joystick_keypad(
      {.read = [](bool *up, bool *down, bool *left, bool *right, bool *enter, bool *escape) {
        // While the self-test overlay is up it owns the stick: nothing reaches
        // the screens behind it, and the stick button closes it once the run
        // has finished. This read runs on the LVGL task, under its lock.
        if (selftest_ui_visible()) {
          *left = *right = *up = *down = *enter = *escape = false;
          if (select_key.exchange(false)) {
            selftest_ui_dismiss();
          }
          return;
        }
        uint32_t key = joy_key.load(); // held, so LVGL can repeat it
        const uint32_t flick = joy_flick.exchange(0);
        if (key == 0) {
          key = flick; // pressed for this one read, released on the next
        }
        *left = key == LV_KEY_LEFT;
        *right = key == LV_KEY_RIGHT;
        *up = key == LV_KEY_UP;
        *down = key == LV_KEY_DOWN;
        *enter = select_key.exchange(false); // one-shot
        *escape = false;
        if (*enter) {
          // The stick button's select, heard like a finger landing on the
          // screen (the touch callback clicks on the press).
          play_click(espp::M5StackTab5::get());
        }
      }});
  joystick_indev = joystick_keypad.get_input_device();
  // The fallback group, for the screens whose content nothing focuses: Drive,
  // Update and Boot. It holds nothing, so the stick's LVGL half is idle there
  // while hold_poll still reads the same latch for the exit hold.
  joystick_group = lv_group_create();
  // The burger menu's rows. Filled per overlay when the menu opens, because
  // every screen carries its own instance of all seven.
  menu_group = lv_group_create();
  lv_indev_set_group(joystick_indev, joystick_group);
  // A backstop for the stick losing its cursor: if its group ever has nothing
  // focused while the screen has settled, hand it back to the screen that is
  // up, as a fresh arrival would. Logged, because it means some path left the
  // group behind and that path wants fixing too.
  lv_timer_create(
      [](lv_timer_t *) {
        lv_group_t *g = lv_indev_get_group(joystick_indev);
        static int lost = 0;
        if (g != nullptr && lv_group_get_focused(g) != nullptr) {
          lost = 0;
          return;
        }
        // Only screens with the burger key, which always has something to
        // focus (Boot and Update have none), and only when it stays lost for
        // two checks in a row: a screen change or a row press in flight
        // passes through an empty group on its way to SCREEN_LOADED.
        if (nav_chrome_of(lv_screen_active()) == nullptr || nav_press_timer != nullptr ||
            ++lost < 2) {
          return;
        }
        lost = 0;
        logger_nav.warn("the stick had nothing focused on {}; re-entering it",
                        active_screen_name());
        nav_arrive(lv_screen_active());
      },
      500, nullptr);
  // hold-to-repeat feel. LVGL's defaults (400 ms then every 100 ms) are tuned
  // for a keyboard and run the settings list far too fast for a joystick you
  // steer with; these are the two knobs if it feels wrong on the bench.
  lv_indev_set_long_press_time(joystick_keypad.get_input_device(), 500);
  lv_indev_set_long_press_repeat_time(joystick_keypad.get_input_device(), 250);

  // Where the shackle sits at rest, so the 01b rise can be undone exactly.
  lv_obj_update_layout(ui_Shackle);
  shackle_rest_y = lv_obj_get_y(ui_Shackle);
  shackle_rest_h = lv_obj_get_height(ui_Shackle);
  lv_arc_set_range(ui_LockRing, 0, kHoldMax);
  lv_obj_set_clickable(ui_LockRing, false);

  // The three push-and-hold gestures, polled by one shared timer — only the
  // gesture whose applies() is true on the current screen can be filling at any
  // moment. The subjects carry the fill, which is how hold_poll tells a hold
  // from a tap and what the ring and Calibrate's meter are bound to.
  lv_subject_init_int(&unlock_stick_gesture.progress, 0);
  lv_subject_init_int(&unlock_button_gesture.progress, 0);
  lv_subject_init_int(&drive_exit_gesture.progress, 0);
  lv_subject_init_int(&calibrate_gesture.progress, 0);
  // The ring round the padlock fills with the stick or the button hold.
  for (HoldGesture *g : {&unlock_stick_gesture, &unlock_button_gesture}) {
    lv_subject_add_observer_obj(&g->progress, lock_ring_hold_observer, ui_LockRing, nullptr);
  }
  // Calibrate's meter shows the hold filling, and is out of sight while it is
  // empty. Held by touch or by the stick button, it is the same fill.
  lv_bar_set_range(ui_CalibrateFill, 0, kHoldMax);
  lv_bar_bind_value(ui_CalibrateFill, &calibrate_gesture.progress);
  lv_obj_bind_flag_if_eq(ui_CalibrateFill, &calibrate_gesture.progress, LV_OBJ_FLAG_HIDDEN, 0);
  lv_obj_set_clickable(ui_CalibrateFill, false);
  lv_timer_create(hold_poll_cb, kHoldPollMs, nullptr);

  // LogScreen: TextArea1 shows the serial output log_capture has kept. Its
  // ErrorBanner5 is left for menu refusals only: a link-lost
  // banner would cover the log at exactly the moment someone wants to read it.
  log_view_init();
  // Down at the newest line leaves the log for the burger key.
  log_view_set_escape(nav_to_key);

  // SeatScreen. Both grids are built here rather than declared with
  // initialisers because the ui_* globals only exist once ui_init has run.
  //
  // The numbers skip 3 and jump to 7: SquareLine renumbered these when the
  // screen was renamed, and re-lettering them would be a permutation that a
  // name-keyed rename pass cannot apply twice. Phase 5 rebuilds this screen
  // from a SeatTile component and settles the names then; until it does, the
  // grid below is the only place the visual order is written down.
  seat_buttons_grid.rows = 3;
  seat_buttons_grid.cols[0] = 2;
  seat_buttons_grid.cell[0][0] = ui_SeatButton1; // Elevation
  seat_buttons_grid.cell[0][1] = ui_SeatButton2; // Backseat
  seat_buttons_grid.cols[1] = 2;
  seat_buttons_grid.cell[1][0] = ui_SeatButton4; // Side Tilt
  seat_buttons_grid.cell[1][1] = ui_SeatButton7; // Setback
  seat_buttons_grid.cols[2] = 2;
  seat_buttons_grid.cell[2][0] = ui_SeatButton5; // Static
  seat_buttons_grid.cell[2][1] = ui_SeatButton6; // Dynamic

  // Spec 04b, top to bottom: the back button, "-" and "+", the three presets.
  seat_adjust_grid.rows = 3;
  seat_adjust_grid.cols[0] = 1;
  seat_adjust_grid.cell[0][0] = ui_SeatBackButton;
  seat_adjust_grid.cols[1] = 2;
  seat_adjust_grid.cell[1][0] = ui_SeatAdjustmentButton1;
  seat_adjust_grid.cell[1][1] = ui_SeatAdjustmentButton2;
  seat_adjust_grid.cols[2] = 3;
  seat_adjust_grid.cell[2][0] = ui_SeatAdjustmentButton3;
  seat_adjust_grid.cell[2][1] = ui_SeatAdjustmentButton4;
  seat_adjust_grid.cell[2][2] = ui_SeatAdjustmentButton5;

  // Neither page's buttons carry a FOCUSED style in the export, so joystick
  // focus would be invisible. Recolour the 2 px border they already have, the
  // same way the settings rows do, so it tracks the day/dark theme instead of
  // being a hardcoded accent.
  //
  // The selector is spelled out rather than written `LV_PART_MAIN |
  // LV_STATE_FOCUSED` as the C export does: C++ deprecates a bitwise OR between
  // two different enum types, and -Werror turns that into a build failure.
  auto style_focus = [](lv_obj_t *button) {
    static constexpr lv_style_selector_t kFocused =
        static_cast<lv_style_selector_t>(LV_PART_MAIN) |
        static_cast<lv_style_selector_t>(LV_STATE_FOCUSED);
    ui_object_set_themeable_style_property(button, kFocused, LV_STYLE_BORDER_COLOR,
                                           _ui_theme_color_focused);
    ui_object_set_themeable_style_property(button, kFocused, LV_STYLE_BORDER_OPA,
                                           _ui_theme_alpha_focused);
  };

  // The label each function button names on the adjustment page, or null for the
  // two inert ones. Indexed to match seat_buttons_grid.
  lv_obj_t *seat_labels[3][2] = {
      {ui_SeatButtonLabel1, ui_SeatButtonLabel2},
      {ui_SeatButtonLabel4, ui_SeatButtonLabel7},
      {nullptr, nullptr},
  };

  seat_group = lv_group_create();
  for (int r = 0; r < seat_buttons_grid.rows; r++) {
    for (int c = 0; c < seat_buttons_grid.cols[r]; c++) {
      lv_obj_t *button = seat_buttons_grid.cell[r][c];
      lv_group_add_obj(seat_group, button);
      lv_obj_add_event_cb(button, grid_key_cb, LV_EVENT_KEY, &seat_buttons_grid);
      lv_obj_add_event_cb(button, seat_click_cb, LV_EVENT_CLICKED, seat_labels[r][c]);
      style_focus(button);
    }
  }

  // The adjustment page: "-"/"+" and the three presets, handled by
  // grid_click_cb against whichever axis the function button picked, and the
  // back button, which closes the page. The design draws them in the negative
  // when pressed or checked; the ring is the cursor, as everywhere else.
  seat_adjust_group = lv_group_create();
  for (int r = 0; r < seat_adjust_grid.rows; r++) {
    for (int c = 0; c < seat_adjust_grid.cols[r]; c++) {
      lv_obj_t *button = seat_adjust_grid.cell[r][c];
      lv_group_add_obj(seat_adjust_group, button);
      lv_obj_add_event_cb(button, grid_key_cb, LV_EVENT_KEY, &seat_adjust_grid);
      if (button == ui_SeatBackButton) {
        lv_obj_add_event_cb(
            button, [](lv_event_t *) { seat_show_buttons_page(); }, LV_EVENT_CLICKED, nullptr);
      } else {
        lv_obj_add_event_cb(button, grid_click_cb, LV_EVENT_CLICKED, &seat_adjust_grid);
      }
      nav_focus_ring(button);
      nav_mirror_states(button);
    }
  }
  // It covers the function buttons: its fill is what hides them.
  keep_overlay_fill(ui_SeatAdjustmentPanel);
  // SeatControlScreen's: only its back button, added each time the screen is built.
  seat_control_group = lv_group_create();

  lv_subject_init_string(&seat_function_subject, seat_function_buf, seat_function_prev_buf,
                         sizeof(seat_function_buf), lv_label_get_text(ui_AngleSettingLabel));
  lv_label_bind_text(ui_AngleSettingLabel, &seat_function_subject, nullptr);

  // The seat values, shared by this screen and the DEBUG ACTUATORS page. These come
  // first because binding to an lv_subject_t means storing a pointer into it: every
  // observer below, and the settings rows built on demand later, read these.
  seat_axis_count = static_cast<uint8_t>(rammp::kSeatAxisCount);
  for (uint8_t i = 0; i < seat_axis_count; i++) {
    lv_subject_init_int(&seat_axis_value[i], kValueUnknown);
    const rammp::SeatAxisSpec &axis = rammp::kSeatAxes[i];
    seat_axis_format[i] = {axis.short_name, axis.label,    axis.min_value, axis.max_value,
                           axis.step,       axis.decimals, axis.unit};
  }

  // The number under each function button, and the pair on the adjustment page,
  // read the values the MCB reports and nothing else: a press asks, and the
  // screen moves when SeatState says the seat did. The export's placeholders
  // ("4.0 in", "12°") are replaced the moment the first sample lands, and read
  // "--" until then.
  lv_obj_t *seat_values[] = {ui_SeatButtonValue1, ui_SeatButtonValue2, ui_SeatButtonValue4,
                             ui_SeatButtonValue5};
  for (uint8_t i = 0; i < seat_axis_count && i < std::size(seat_values); i++) {
    lv_subject_add_observer_obj(&seat_axis_value[i], seat_button_value_observer, seat_values[i],
                                &seat_axis_format[i]);
    lv_subject_add_observer_obj(&seat_axis_value[i], seat_angle_observer, ui_AngleLabel, nullptr);
  }

  // Hand the joystick between groups as the screen changes. Every screen
  // ui_init builds, so each route in and out is covered; the ones built on
  // demand register it in their own *_screen_ensure().
  for (lv_obj_t *screen : {ui_LockedScreen, ui_DriveScreen, ui_SeatScreen, ui_BenchGateScreen,
                           ui_JoystickScreen, ui_LogScreen, ui_UpdateScreen}) {
    lv_obj_add_event_cb(screen, screen_loaded_cb, LV_EVENT_SCREEN_LOADED, nullptr);
  }

  // LV_USE_PERF_MONITOR makes lv_display_create() show the overlay immediately
  // (lv_display.c calls lv_sysmon_show_performance), so start it hidden — it is
  // a debug readout, not part of the normal HMI. The label already exists by
  // now, which is what makes the hide safe. The "FPS counter" Skunk Works slot
  // toggles it from here on.
  lv_sysmon_hide_performance(lv_display_get_default());

  // Remove the redundant nested background fills (see strip_redundant_backgrounds).
  strip_all_overdraw();

  // Leave the boot logo. Spec V1 did this with a screen-change event set in
  // SquareLine; firmware owns it now, because the honest moment to leave is
  // when everything behind the first screen is wired -- which is here, not a
  // fixed delay the designer picked. kBootHoldMs is only so the wordmark is
  // readable rather than a flash.
  //
  // LockedScreen and not DriveScreen: locked_subject starts at 1 and the chair
  // does not drive until someone unlocks it.
  static constexpr uint32_t kBootHoldMs = 1200;
  lv_timer_t *boot_done = lv_timer_create(
      [](lv_timer_t *) {
        _ui_screen_change(&ui_LockedScreen, LV_SCREEN_LOAD_ANIM_FADE_ON, 280, 0,
                          &ui_LockedScreen_screen_init);
      },
      kBootHoldMs, nullptr);
  lv_timer_set_repeat_count(boot_done, 1);

  // The self test's checks and their limits are in selftest_spec.h;
  // selftest.cpp measures them. Started from the "Self test" Skunk Works slot,
  // or by a PC over RTPS (scripts/rtps_selftest.py) — which is why this comes
  // before rtps_comms_start: selftest_init registers the self-test RTPS
  // handlers.
  selftest_init({
      .lvgl_mutex = &lvgl_mutex,
      .imu_accel_mg = []() -> std::optional<int32_t> {
        // the cached reading the data display task keeps fresh, so no bus traffic
        auto imu = espp::M5StackTab5::get().imu();
        if (!imu) {
          return std::nullopt;
        }
        const auto a = imu->get_accelerometer();
        return static_cast<int32_t>(
            std::lround(std::sqrt(a.x * a.x + a.y * a.y + a.z * a.z) * 1000.0f));
      },
      .rtc_seconds = []() -> std::optional<int64_t> {
        std::tm now{};
        if (!espp::M5StackTab5::get().get_rtc_time(now)) {
          return std::nullopt;
        }
        return static_cast<int64_t>(std::mktime(&now));
      },
      .battery_mv = []() -> std::optional<int32_t> {
        const auto battery = espp::M5StackTab5::get().get_battery_status();
        // is_present only says the INA226 answered. Whether the reading is a
        // pack at all is the self test's call (pwr.vbat in selftest_spec.h),
        // so the raw voltage goes through and can be seen in its detail.
        if (!battery.is_present) {
          return std::nullopt;
        }
        return static_cast<int32_t>(std::lround(battery.voltage_v * 1000.0f));
      },
      // 0..100: app_main sets 75.0f
      .backlight_percent = []() -> int32_t {
        return static_cast<int32_t>(std::lround(espp::M5StackTab5::get().brightness()));
      },
      .i2c_probe =
          [](uint8_t address) {
            return espp::M5StackTab5::get().internal_i2c().probe_device(address);
          },
      .boot_i2c_devices = found_addresses,
      .drv2605_status = drv2605_status,
      .drv2605_play = drv2605_play_click,
      .da7280_found = std::find(found_addresses.begin(), found_addresses.end(), kDa7280Address) !=
                      found_addresses.end(),
      .direct_render = direct_render,
      .joystick_cal_centers_mv = []() -> std::optional<std::array<float, 3>> {
        if (!joystick_cal_saved()) {
          return std::nullopt;
        }
        const JoystickCal cal = joystick_cal_current();
        return std::array<float, 3>{cal[JOY_HORIZONTAL].center_mv, cal[JOY_VERTICAL].center_mv,
                                    cal[JOY_TWIST].center_mv};
      },
  });

  // BenchGateScreen: the PIN pad and its four dots.
  //
  // The checkboxes need no observer of their own - each one is CHECKED exactly
  // when the entry has reached it, which lv_obj_bind_state_if_ge says directly.
  lv_subject_init_int(&rd_pin_len_subject, 0);
  lv_subject_init_string(&rd_pin_message_subject, rd_pin_message_buf, rd_pin_message_prev_buf,
                         sizeof(rd_pin_message_buf), kRdPinPromptText);
  lv_label_bind_text(ui_BenchIntro, &rd_pin_message_subject, nullptr);

  // The dots. The export draws them as an empty outline with no CHECKED look of
  // its own, so a filled one is added here in the theme's text colour -- and
  // themeable rather than a literal, so it follows a day/dark switch.
  lv_obj_t *rd_dots[kRdPinLen] = {ui_BenchPinDot1, ui_BenchPinDot2, ui_BenchPinDot3,
                                  ui_BenchPinDot4};
  static constexpr lv_style_selector_t kMainChecked =
      static_cast<lv_style_selector_t>(LV_PART_MAIN) |
      static_cast<lv_style_selector_t>(LV_STATE_CHECKED);
  for (int i = 0; i < kRdPinLen; i++) {
    ui_object_set_themeable_style_property(rd_dots[i], kMainChecked, LV_STYLE_BG_COLOR,
                                           _ui_theme_color_text);
    ui_object_set_themeable_style_property(rd_dots[i], kMainChecked, LV_STYLE_BG_OPA,
                                           _ui_theme_alpha_text);
    lv_obj_bind_state_if_ge(rd_dots[i], &rd_pin_len_subject, LV_STATE_CHECKED, i + 1);
  }

  // The pad, in the order it is drawn: three rows of three, then 0 and
  // backspace under the middle and right columns. Each button carries its digit
  // as user_data, and the grid gives the joystick the 2D walk the buttonmatrix
  // used to bring with it.
  rd_grid.rows = 4;
  lv_obj_t *rd_keys[4][kGridMaxCols] = {
      {ui_BenchKey1, ui_BenchKey2, ui_BenchKey3},
      {ui_BenchKey4, ui_BenchKey5, ui_BenchKey6},
      {ui_BenchKey7, ui_BenchKey8, ui_BenchKey9},
      {nullptr, ui_BenchKey0, ui_BenchKeyBack},
  };
  const int rd_digits[4][kGridMaxCols] = {
      {1, 2, 3},
      {4, 5, 6},
      {7, 8, 9},
      {0, 0, kRdBack},
  };
  rd_group = lv_group_create();
  for (int r = 0; r < rd_grid.rows; r++) {
    rd_grid.cols[r] = kGridMaxCols;
    for (int c = 0; c < kGridMaxCols; c++) {
      lv_obj_t *key = rd_keys[r][c];
      rd_grid.cell[r][c] = key;
      if (key == nullptr) {
        continue; // the hole under "7"
      }
      lv_group_add_obj(rd_group, key);
      lv_obj_add_event_cb(key, rd_keypad_cb, LV_EVENT_CLICKED,
                          reinterpret_cast<void *>(static_cast<intptr_t>(rd_digits[r][c])));
      lv_obj_add_event_cb(key, grid_key_cb, LV_EVENT_KEY, &rd_grid);
      // The cursor is the same focus ring as every other button; a press is
      // the key's negative (the export's PRESSED style), carried to its label.
      nav_focus_ring(key);
      nav_mirror_states(key);
      clear_click_focusable_recursive(key);
    }
  }

  // SettingsScreen: what outlives the screen, which is built on demand
  // (settings_screen_ensure). The seat values it steps are initialised further
  // up, with the seat screen that shares them.

  lv_subject_init_int(&actuator_reject_subject, kActuatorRejectNone);
  actuator_reject_timer =
      lv_timer_create(actuator_reject_clear_cb, kActuatorRejectFlashMs, nullptr);
  lv_timer_pause(actuator_reject_timer);
  press_flash_timer = lv_timer_create(press_flash_cb, kPressFlashMs, nullptr);
  lv_timer_pause(press_flash_timer);
  setting_group = lv_group_create();
  for (lv_subject_t &position : motor_position) {
    lv_subject_init_int(&position, kValueUnknown);
  }
  lv_timer_create(motor_jog_poll_cb, kMotorJogResendMs, nullptr);
  lv_timer_create(base_pose_poll_cb, kBasePoseResendMs, nullptr); // Base poses: hold-to-run
  protobob_load(); // ProtoBOB on or off, as it was left
  drive_hint_refresh();
  lv_timer_create(protobob_poll_cb, protobob::kTickMs, nullptr); // ProtoBOB: moves, brakes

  // Initialised before the screen's warning panel ever binds to it.
  lv_subject_init_int(&setting_page_subject, SETTINGS_PAGE_UI);

  // SCREEN BRIGHTNESS no longer needs a button of its own: "UI Settings" in
  // the burger menu opens page 0, which is that page (setting_page_open(0) in
  // nav_go). Add a second page to settings_spec.h and the screen grows a
  // chooser; until then the menu row IS the chooser.

  // SkunkWorksScreen: what outlives the screen, which is built on demand
  // (actions_screen_ensure).
  actions_group = lv_group_create();

  // DiagnosticsScreen: what outlives the screen, which is built on demand
  // (diagnostics_screen_ensure). The menu row goes through diagnostics_open
  // rather than a SquareLine screen-change action, which would build the
  // screen without any of that.
  diag_group = lv_group_create();

  // The overlay hardcodes LVGL's 14 px default font (lv_sysmon_create sets no
  // font at all), which is unreadable on a 1280x720 panel at arm's length.
  // There's no API or Kconfig for it, but the label is parented to the sys
  // layer, and with LV_USE_MEM_MONITOR off it is that layer's only child.
  if (lv_obj_t *perf_label =
          lv_obj_get_child(lv_display_get_layer_sys(lv_display_get_default()), 0)) {
    lv_obj_set_style_text_font(perf_label, &lv_font_montserrat_48, 0);
    lv_obj_set_style_pad_all(perf_label, 10, 0); // grow the backing box to match
  }

  logger.info("Initializing touch...");
  if (!tab5.initialize_touch(touch_callback)) {
    logger.error("Failed to initialize touch!");
    return;
  }
  if (auto touchpad = tab5.touchpad_input()) {
    std::lock_guard<std::recursive_mutex> lock(lvgl_mutex);
    flip_wrap_touch(touchpad->get_touchpad_input_device());
  }

  // start a simple thread to do the lv_task_handler every 8ms — the refresh
  // timer runs at 16ms (60 fps), polling at twice that rate keeps its firing
  // jitter well under a frame
  logger.info("Starting LVGL task...");
  espp::Task lv_task(
      {.callback = [](std::mutex &m, std::condition_variable &cv) -> bool {
         // steady_clock, never high_resolution_clock: on ESP-IDF that one is the
         // wall clock, which the MCB's time moves (see "TopBar clock"), and
         // wait_until on a wall clock that steps back sleeps out the whole step
         // - the screen froze for as long as the clock went back.
         auto start_time = std::chrono::steady_clock::now();
         {
           std::lock_guard<std::recursive_mutex> lock(lvgl_mutex);
           if (kFpsStress) {
             lv_obj_invalidate(lv_screen_active());
           }
           lv_task_handler();
         }
         if (kFpsInstrument) {
           static int64_t last_report_us = 0;
           const int64_t now_us = esp_timer_get_time();
           if (last_report_us == 0)
             last_report_us = now_us;
           if (now_us - last_report_us >= 1000000) {
             const uint32_t frames = fps_frames.exchange(0);
             const uint64_t total_us = fps_render_us_total.exchange(0);
             const uint32_t max_us = fps_render_us_max.exchange(0);
             const float secs = (now_us - last_report_us) / 1e6f;
             last_report_us = now_us;
             fmt::print("[FPS] {:.1f} fps | render avg {:.2f} ms | max {:.2f} ms\n", frames / secs,
                        frames ? (total_us / 1000.0f) / frames : 0.0f, max_us / 1000.0f);
           }
         }
         std::unique_lock<std::mutex> lock(m);
         // Always yield at least one tick: once a render cycle exceeds 8 ms
         // the deadline is already past and wait_until returns without
         // yielding, which pins core 1 at priority 20 and starves IDLE1.
         const auto deadline = std::max(start_time + 8ms, std::chrono::steady_clock::now() + 1ms);
         cv.wait_until(lock, deadline, []() { return false; });
         return false;
       },
       .task_config = {
           .name = "lv_task",
           // Measured peak ~6 KB (self test mem.stk_lvgl: 26964 B of 32 KB
           // never used). The stack is internal DMA-capable RAM, which RTPS
           // start-up runs dry on: at 32 KB the W5500 driver's bounce buffer
           // failed to allocate and the board boot-looped. mem.stk_lvgl
           // guards the headroom.
           .stack_size_bytes = 16 * 1024,
           .priority = 20,
           .core_id = 1,
       }});
  if (!lv_task.start()) {
    logger.error("Failed to start LVGL task!");
    return;
  }

  // load the audio file (wav file bundled in memory)
  size_t wav_size = 0;
  size_t wav_sample_rate = 0;
  if (!load_audio(wav_size, wav_sample_rate)) {
    logger.error("Failed to load audio file!");
    return;
  }
  logger.info("Loaded {} bytes of audio", wav_size);

  logger.info("Setting audio sample rate to {} Hz", wav_sample_rate);
  tab5.audio_sample_rate(wav_sample_rate);

  // unmute the audio and set the volume to 60%
  tab5.mute(false);
  tab5.volume(60.0f);

  // (brightness is the saved setting, applied when brightness_subject is bound)

  // make a task to read out various data such as IMU, battery monitoring, etc.
  // and print it to screen
  logger.info("Starting data display task...");
  espp::Task imu_task(
      {.callback = [&](std::mutex &m, std::condition_variable &cv) -> bool {
         // sleep first in case we don't get IMU data and need to exit early
         {
           std::unique_lock<std::mutex> lock(m);
           cv.wait_for(lock, 20ms);
         }
         static auto &tab5 = espp::M5StackTab5::get();
         static auto imu = tab5.imu();

         //////////////////////////////////////////////////////////////////////////
         // Update the Date/Time from the RTC
         //////////////////////////////////////////////////////////////////////////
         std::tm rtc_time;
         std::string rtc_text = "";
         if (tab5.get_rtc_time(rtc_time)) {
           rtc_text = fmt::format("\n{:%Y-%m-%d %H:%M:%S}\n", rtc_time);
         }

         //////////////////////////////////////////////////////////////////////////
         // Update the battery status
         //////////////////////////////////////////////////////////////////////////
         auto battery_status = tab5.read_battery_status();
         std::string battery_text =
             fmt::format("\nBattery: {:0.2f} V, {:0.1f} mA, {:0.1f} %, Charging: {}\n",
                         battery_status.voltage_v, battery_status.current_ma,
                         battery_status.charge_percent, battery_status.is_charging ? "Yes" : "No");

         auto now = esp_timer_get_time(); // time in microseconds
         static auto t0 = now;
         auto t1 = now;
         float dt = (t1 - t0) / 1'000'000.0f; // convert us to s
         t0 = t1;

         //////////////////////////////////////////////////////////////////////////
         // Update the IMU data
         //////////////////////////////////////////////////////////////////////////
         std::error_code ec;
         // update the imu data
         if (!imu->update(dt, ec)) {
           return false;
         }
         // get accel
         auto accel = imu->get_accelerometer();
         auto gyro = imu->get_gyroscope();
         auto temp = imu->get_temperature();
         auto orientation = imu->get_orientation();
         auto gravity_vector = imu->get_gravity_vector();
         // invert the axes
         gravity_vector.y = -gravity_vector.y;
         gravity_vector.x = -gravity_vector.x;

         // now update the gravity vector line to show the direction of "down"
         // taking into account the configured rotation of the display
         auto rotation = lv_display_get_rotation(lv_display_get_default());
         if (rotation == LV_DISPLAY_ROTATION_90) {
           std::swap(gravity_vector.x, gravity_vector.y);
           gravity_vector.x = -gravity_vector.x;
         } else if (rotation == LV_DISPLAY_ROTATION_180) {
           gravity_vector.x = -gravity_vector.x;
           gravity_vector.y = -gravity_vector.y;
         } else if (rotation == LV_DISPLAY_ROTATION_270) {
           std::swap(gravity_vector.x, gravity_vector.y);
           gravity_vector.y = -gravity_vector.y;
         }

         // separator for imu
         std::string imu_text = "\nIMU Data:\n";
         imu_text += fmt::format("Accel: {:02.2f} {:02.2f} {:02.2f}\n", accel.x, accel.y, accel.z);
         imu_text += fmt::format("Gyro: {:03.2f} {:03.2f} {:03.2f}\n", espp::deg_to_rad(gyro.x),
                                 espp::deg_to_rad(gyro.y), espp::deg_to_rad(gyro.z));
         imu_text += fmt::format("Angle: {:03.2f} {:03.2f}\n", espp::rad_to_deg(orientation.roll),
                                 espp::rad_to_deg(orientation.pitch));
         imu_text += fmt::format("Temp: {:02.1f} C\n", temp);

         // use the pitch to to draw a line on the screen indiating the
         // direction from the center of the screen to "down"
         int x0 = tab5.rotated_display_width() / 2;
         int y0 = tab5.rotated_display_height() / 2;

         int x1 = x0 + 50 * gravity_vector.x;
         int y1 = y0 + 50 * gravity_vector.y;

         static lv_point_precise_t line_points0[2] = {};
         line_points0[0].x = x0;
         line_points0[0].y = y0;
         line_points0[1].x = x1;
         line_points0[1].y = y1;

         // Now show the madgwick filter
         auto madgwick_orientation = madgwick_filter_fn(dt, accel, gyro);
         float roll = madgwick_orientation.roll;
         float pitch = madgwick_orientation.pitch;
         [[maybe_unused]] float yaw = madgwick_orientation.yaw;
         float vx = sin(pitch);
         float vy = -cos(pitch) * sin(roll);
         [[maybe_unused]] float vz = -cos(pitch) * cos(roll);

         // invert the axes
         vx = -vx;
         vy = -vy;

         // now update the line to show the direction of "down" based on the
         // configured rotation of the display
         if (rotation == LV_DISPLAY_ROTATION_90) {
           std::swap(vx, vy);
           vx = -vx;
         } else if (rotation == LV_DISPLAY_ROTATION_180) {
           vx = -vx;
           vy = -vy;
         } else if (rotation == LV_DISPLAY_ROTATION_270) {
           std::swap(vx, vy);
           vy = -vy;
         }

         x1 = x0 + 50 * vx;
         y1 = y0 + 50 * vy;

         static lv_point_precise_t line_points1[2] = {};
         line_points1[0].x = x0;
         line_points1[0].y = y0;
         line_points1[1].x = x1;
         line_points1[1].y = y1;

         std::string text = fmt::format("{}\n\n\n\n\n", label_text);
         text += battery_text;
         text += rtc_text;
         text += imu_text;

         std::lock_guard<std::recursive_mutex> lock(lvgl_mutex);
         lv_label_set_text(label, text.c_str());
         lv_line_set_points(line0, line_points0, 2);
         lv_line_set_points(line1, line_points1, 2);

         return false;
       },
       .task_config = {
           .name = "Data Display Task",
           .stack_size_bytes = 6 * 1024,
           .priority = 10,
           .core_id = 1,
       }});
  imu_task.start();

  // guards the joystick range-mapping math (center/range deadbands, circular
  // clamp, and that twist stays independent of the X/Y gimbal). Asserts, so it
  // aborts loudly on a regression; compiles to nothing under NDEBUG.
  espp::joystick_selftest();

  logger.info("Starting continuous adc...");

  // X/Y: ADC1_CH0/CH1 = GPIO16/GPIO17 on the M5-Bus header.
  // Twist: ADC2_CH3 = GPIO52 on the M5-Bus (the W5500 INT moved to GPIO4 to
  // free it — analog inputs can't be re-routed through the GPIO matrix).
  // The twist channel is sampled oneshot rather than through the continuous
  // driver: mixing both units via ADC_CONV_BOTH_UNIT produced a stream of
  // invalid DMA frames on the P4 (log spam that starved LVGL's first frame).
  std::vector<espp::AdcConfig> channels{
      {.unit = ADC_UNIT_1, .channel = ADC_CHANNEL_0, .attenuation = ADC_ATTEN_DB_12},
      {.unit = ADC_UNIT_1, .channel = ADC_CHANNEL_1, .attenuation = ADC_ATTEN_DB_12}};
  static const espp::AdcConfig twist_channel{
      .unit = ADC_UNIT_2, .channel = ADC_CHANNEL_3, .attenuation = ADC_ATTEN_DB_12};
  // this initailizes the DMA and filter task for the continuous adc
  espp::ContinuousAdc adc({.sample_rate_hz = 1 * 1000,
                           .channels = channels,
                           .convert_mode = ADC_CONV_SINGLE_UNIT_1,
                           .window_size_bytes = 1024,
                           .log_level = espp::Logger::Verbosity::WARN});
  adc.start();
  static espp::OneshotAdc twist_adc({.unit = ADC_UNIT_2, .channels = {twist_channel}});

  // Joystick calibration: where each axis rests and the two ends of its travel,
  // in raw mV. Measured per unit by CALIBRATE on the JoystickTest screen and
  // kept in flash (joystick_cal.cpp); these ideal-divider values are only what
  // a unit that was never calibrated runs on, and WILL be off on real hardware.
  // How the travel is mapped (deadzones, axis wiring) is under "Joystick
  // mapping" at the top of this file.
  static constexpr JoystickAxisCal kIdealAxis{
      .min_mv = 0.0f, .center_mv = 1650.0f, .max_mv = 3300.0f};
  const JoystickCal joystick_cal = joystick_cal_load({kIdealAxis, kIdealAxis, kIdealAxis});
  static espp::Joystick stick({.x_calibration = stick_horizontal_config(joystick_cal),
                               .y_calibration = stick_vertical_config(joystick_cal),
                               .z_calibration = stick_twist_config(joystick_cal),
                               .type = espp::Joystick::Type::CIRCULAR,
                               .center_deadzone_radius = kStickCenterDeadzoneRadius,
                               .range_deadzone = kStickRangeDeadzone,
                               .log_level = espp::Logger::Verbosity::WARN});

  // customization knobs: sampling/LVGL/RTPS cadence, and how often the serial
  // line is printed. The log is divided down because 30 lines/s is the
  // console-flood pattern that starved LVGL once before.
  static constexpr auto kAdcUpdatePeriod = 33ms; // 30 Hz: ADC read, LVGL bars, RTPS publish
  // Twist is the noisy axis (~50 mV peak-to-peak at rest, where X/Y read ~1
  // mV): each cycle averages this many oneshot reads of it, which costs no
  // lag, then lowpasses the result to iron out what is left. 80 ms is short
  // enough that the chair does not feel late to turn.
  static constexpr int kTwistOversample = 8;
  static espp::SimpleLowpassFilter twist_lowpass({.time_constant = 0.08f});
  auto adc_task_fn = [&adc, &channels](std::mutex &m, std::condition_variable &cv) {
    // see the AXIS WIRING note at the calibrations: CH1 is horizontal, CH0 is
    // vertical
    auto vert_mv = adc.get_mv(channels[0]);  // ADC1_CH0 (GPIO16)
    auto horiz_mv = adc.get_mv(channels[1]); // ADC1_CH1 (GPIO17)
    // twist pot on ADC2 (GPIO52), sampled oneshot — see comment at the
    // channel definitions above — and averaged (kTwistOversample)
    std::optional<float> twist_mv;
    {
      float sum = 0.0f;
      int reads = 0;
      for (int i = 0; i < kTwistOversample; ++i) {
        if (auto mv = twist_adc.read_mv(twist_channel)) {
          sum += *mv;
          ++reads;
        }
      }
      if (reads > 0) {
        twist_mv = sum / static_cast<float>(reads);
      }
    }

    bool adc_published = false;
    if (vert_mv && horiz_mv && twist_mv) {
      // A calibration run just finished: switch to it here, between two
      // samples, on the task that owns the stick.
      if (auto cal = joystick_cal_take_new()) {
        stick_apply_cal(stick, *cal);
      }
      const float twist_smoothed = twist_lowpass(*twist_mv);
      joystick_cal_note_raw(*horiz_mv, *vert_mv, twist_smoothed);
      // While a calibration run owns the stick nothing downstream may act on
      // it: the user is being told to push it to every end in turn.
      const bool calibrating = joystick_cal_running();

      // raw mV -> calibrated [-1,1] per axis: circular deadzone on the X/Y
      // gimbal, twist mapped independently by its own range mapper. X is the
      // horizontal channel, Y the vertical one (inverted, see "Joystick
      // mapping").
      stick.update(*horiz_mv, *vert_mv, twist_smoothed);
      // The stick as mounted: UI Settings can swap its axes and mirror either
      // one. Applied here, once, so the bars, the UI keys and the MCB all get
      // the same stick. Swap first, then mirror, so "mirror left/right" always
      // means the direction the user pushes, whatever the swap did.
      float stick_x = stick.x();
      float stick_y = stick.y();
      if (stick_swap.load()) {
        std::swap(stick_x, stick_y);
      }
      if (stick_invert_x.load()) {
        stick_x = -stick_x;
      }
      if (stick_invert_y.load()) {
        stick_y = -stick_y;
      }

      // Analog -> keypad level. Schmitt trigger (engage past kKeyEngage, release
      // below kKeyRelease) so the boundary can't chatter; between the two
      // thresholds the previous state holds. The direction is recomputed every
      // cycle, so rolling the stick from one direction to another re-aims
      // without needing to pass through center. The larger component wins, so a
      // diagonal resolves to one direction rather than two.
      //
      // How far the stick must go to count as a key is the UI Settings stick
      // sensitivity, 1..10. stick.x()/y() are rescaled past the circular dead
      // zone -- 0 at its edge, 1 at the gate -- so the thresholds are fractions
      // of the travel OUTSIDE it: level 1 engages at 0.30 (about 36% of the
      // full throw), level 10 at 0.01, the moment the stick leaves the dead
      // zone, and the default 9 at ~0.04 (about 14%; it was 0.06, and 0.20
      // before that). Release is half the engage, so the key lets go on the
      // way back rather than chattering at the boundary. The dead zone itself
      // (kStickCenterDeadzoneRadius, shared with driving) is what keeps rest
      // noise from engaging at any level.
      const int level = std::clamp<int>(stick_sensitivity.load(), SETTINGS_STICK_SENSITIVITY_MIN,
                                        SETTINGS_STICK_SENSITIVITY_MAX);
      const float kKeyEngage = 0.30f - (level - 1) * (0.29f / 9.0f);
      const float kKeyRelease = kKeyEngage * 0.5f;
      {
        static bool engaged = false;
        static bool takes_over = false;
        const bool was_engaged = engaged;
        const float x = stick_x;
        const float y = stick_y;
        const float mag = std::max(std::abs(x), std::abs(y));
        if (calibrating) {
          engaged = false; // "hold LEFT" must not page the menus or exit
        } else if (mag > kKeyEngage) {
          engaged = true;
        } else if (mag < kKeyRelease) {
          engaged = false;
        }
        // Like the button: a push that began in a mode it ends (stick_ends_mode) is
        // spent on ending it and moves no focus until the stick is let go.
        if (!engaged) {
          takes_over = false;
        } else if (!was_engaged && stick_ends_mode()) {
          takes_over = true;
          if (push_assist.load() && drive_start_button.load()) {
            push_assist_refused_input.store(true); // the button ends it, not the stick
          }
        }
        const uint32_t was = joy_key.load();
        if (remote_key.load() != 0) {
          joy_key.store(remote_key.load());
        } else if (!engaged || takes_over) {
          joy_key.store(0);
        } else if (std::abs(x) >= std::abs(y)) {
          joy_key.store(x > 0 ? LV_KEY_RIGHT : LV_KEY_LEFT);
        } else {
          // +Y is up after the vertical axis's inversion, and up the list is prev
          joy_key.store(y > 0 ? LV_KEY_UP : LV_KEY_DOWN);
        }
        // A fresh engage (or a re-aim) is latched for the keypad; see joy_flick.
        if (const uint32_t now = joy_key.load(); now != 0 && now != was) {
          joy_flick.store(now);
        }
      }
      {
        // lv_subject_set_int runs the bar's observer callback synchronously,
        // which touches the widget, so it needs the LVGL lock. Tried, not
        // waited for: the UI holds it for a whole frame (a full redraw is
        // ~100 ms, more with Flip screen), and the stick's path to the MCB
        // below must not queue behind a render. A busy UI just gets the bars
        // one cycle later.
        std::unique_lock<std::recursive_mutex> lock(lvgl_mutex, std::try_to_lock);
        if (lock.owns_lock()) {
          lv_subject_set_int(&adc_x_subject, static_cast<int32_t>(stick_x * 100.0f));
          lv_subject_set_int(&adc_y_subject, static_cast<int32_t>(stick_y * 100.0f));
          lv_subject_set_int(&adc_twist_subject, static_cast<int32_t>(stick.z() * 100.0f));
        }
      }

      // send the MCB the same calibrated -1..+1 values the bars show (+Y
      // forward, deadzones applied), so it needs no calibration of its own.
      // Centred whenever the stick is doing something else: while a
      // calibration run sweeps it, and whenever it is walking the UI rather
      // than driving -- any screen but Drive, or Drive with the menu open
      // (stick_drives). Drive stays ACTIVE across the menu and the other
      // screens, as the spec draws it, so this is what keeps a push meant for
      // the next row from moving the chair. The bars keep moving, to show the
      // stick is being read. Quiet no-op until RTPS is up and a subscriber is
      // discovered. In AUTONOMOUS the stick goes out whatever the screen, even
      // mid-calibration: there it only ever stops the chair (stick_takes_over).
      // And centred after a request to drive until the stick has come back to its
      // dead zone (exactly 0 there), so a push still held from the Locked screen
      // never becomes a drive (stick_wait_centre).
      if (stick_x == 0.0f && stick_y == 0.0f) {
        stick_wait_centre.store(false);
      }
      stick_off_centre.store(stick_x != 0.0f || stick_y != 0.0f || stick.z() != 0.0f);
      // PUSH_ASSIST ends on the input "Start driving" names: any stick movement out of
      // its dead zones (every axis reads exactly 0 inside them), or the button. The MIB
      // does not read the stick in push assist, so the HMI asks it to leave.
      if (push_assist.load()) {
        const bool moved = stick_x != 0.0f || stick_y != 0.0f || stick.z() != 0.0f;
        if (drive_start_button.load() ? joy_button_pressed.load() : moved) {
          push_assist_exit();
        }
      }
      const bool neutral = !stick_takes_over.load() &&
                           (calibrating || !stick_drives.load() || stick_wait_centre.load());
      adc_published = rtps_comms_publish_adc(
          neutral ? 0.0f : stick_x, neutral ? 0.0f : stick_y, neutral ? 0.0f : stick.z(),
          joy_button_pressed.load() ? rammp::Buttons::JOYSTICK : rammp::Buttons::NONE);

      // On SeatControlScreen the stick goes to the seat or the swivel instead, on
      // that one's own topic, as it is. Only while it is up (stick_seat), then a
      // centred stick kSeatStickStopSamples times, so the seat is told to stop
      // rather than left to time out on a stream that just ended.
      {
        const rammp::Buttons buttons =
            joy_button_pressed.load() ? rammp::Buttons::JOYSTICK : rammp::Buttons::NONE;
        static constexpr int kSeatStickStopSamples = 10; // ~1/3 s at kAdcUpdatePeriod
        static SeatStick moving = SeatStick::NONE;       // the topic last sent a live stick
        static int stop_left = 0;
        const SeatStick target = calibrating ? SeatStick::NONE : stick_seat.load();
        if (target != SeatStick::NONE) {
          if (moving != SeatStick::NONE && moving != target) {
            rtps_comms_publish_seat_stick(moving, 0.0f, 0.0f, 0.0f, rammp::Buttons::NONE);
          }
          rtps_comms_publish_seat_stick(target, stick_x, stick_y, stick.z(), buttons);
          moving = target;
          stop_left = kSeatStickStopSamples;
        } else if (stop_left > 0) {
          rtps_comms_publish_seat_stick(moving, 0.0f, 0.0f, 0.0f, rammp::Buttons::NONE);
          stop_left--;
        }
      }
    }
    // Every cycle, valid or not: the self test measures the loop's cadence and
    // how often a read fails, as well as the values. A no-op unless a run is
    // capturing. X is the horizontal channel, as everywhere above.
    selftest_note_adc(vert_mv && horiz_mv && twist_mv, horiz_mv.value_or(0.0f),
                      vert_mv.value_or(0.0f), twist_mv.value_or(0.0f), adc_published,
                      joy_button_pressed.load());

    // NOTE: sleeping in this way allows the sleep to exit early when the
    // task is being stopped / destroyed
    {
      std::unique_lock<std::mutex> lk(m);
      cv.wait_for(lk, kAdcUpdatePeriod);
    }
    // don't want to stop the task
    return false;
  };
  auto adc_task = espp::Task({.callback = adc_task_fn,
                              .task_config = {.name = "Read ADC"},
                              .log_level = espp::Logger::Verbosity::INFO});
  adc_task.start();

  // bring up W5500 Ethernet + RTPS last so a missing cable / module can't
  // delay the HMI; on failure the UI keeps running without comms
  logger.info("Starting RTPS comms...");
  // remote LCD brightness (rtps_brightness.py on the PC); floor at 5% so a
  // remote command can't turn the screen fully off. brightness() drives the
  // backlight directly (no LVGL), so it's safe from the RTPS receive task.
  rtps_comms_on_brightness(
      [](float percent) { brightness_set(static_cast<int>(std::lround(percent))); });
  // MCB status -> the two DriveBand labels. Runs on the RTPS receive task,
  // so it only writes subjects — and takes the LVGL lock to do it, because
  // lv_subject_set_int runs the observers synchronously on this task and they
  // touch widgets.
  // RTPS handlers run on the RTPS task: subjects only, under the LVGL lock.
  rtps_comms_on_mib_status([](const rammp::MibStatus &status) {
    clock_note_mcb_time(status); // no LVGL: sets the system clock and the RTC
    // Before the state subject, whose observers may ask the MIB to drive: by then a
    // MIB that has left AUTONOMOUS no longer gets the stick.
    stick_takes_over.store(status.system_state == rammp::MibSystemState::AUTONOMOUS);
    push_assist.store(status.system_state == rammp::MibSystemState::PUSH_ASSIST);
    std::lock_guard<std::recursive_mutex> lock(lvgl_mutex);
    lv_subject_set_int(&mib_state_subject, static_cast<int32_t>(status.system_state));
    // What the MIB is actually driving with: the three profile buttons highlight from
    // this, so they follow the chair even when something else changed it.
    lv_subject_set_int(&drive_profile_subject, static_cast<int32_t>(status.active_profile));
    // m/s on the wire, mph on the dial: the shared spec carries the real
    // quantity and the unit on the label is ours to pick.
    lv_subject_set_int(&speed_tenths_subject, speed_display_tenths(status.speed));
    // copy_string cuts each text to its subject's buffer (RAMMP_*_LEN). drive_text_subject
    // stays empty: the MIB sends one wording, and the state label is where it belongs.
    lv_subject_copy_string(&state_text_subject, status.status_text.c_str());
    // The message's default, "No error", is the MIB not saying why: the banners take
    // an empty error_message as that and fall back to their own wording.
    static const std::string kNoError = rammp::MibStatus{}.error_message;
    lv_subject_copy_string(&error_text_subject,
                           status.error_message == kNoError ? "" : status.error_message.c_str());
    lv_subject_copy_string(&error_footer_subject, status.error_footer.c_str());
    seat_apply_state(status.current_seat_state);
  });
  rtps_comms_on_diagnostics([](const rammp::Diagnostics &diag) {
    std::lock_guard<std::recursive_mutex> lock(lvgl_mutex);
    for (size_t i = 0; i < std::min<size_t>(diag.items.size(), rammp::kDiagCount); i++) {
      const auto &values = diag.items[i].values;
      for (size_t f = 0; f < std::min<size_t>(values.size(), rammp::kDiagFields); f++) {
        lv_subject_set_int(&diag_value[i][f], values[f]);
      }
    }
  });
  rtps_comms_on_motors(motors_receive); // no lvgl_mutex: see motors_receive
  rtps_comms_on_base_status(base_status_receive); // the same, for the Base poses tiles
  rtps_comms_on_seat_move_status(seat_move_status_receive); // ProtoBOB's seat page
  if (!rtps_comms_start()) {
    logger.warn("RTPS comms not started (Ethernet bring-up failed)");
  }

  // The remote UI debug channel (CONFIG_HMI_REMOTE_UI, off by default). Last,
  // because it drives everything above it: input goes into the same latches the
  // ADC task and the GPIO48 callback write, so what a script exercises is the
  // real handling and not a parallel path.
  remote_ui_start({
      .lvgl_mutex = &lvgl_mutex,
      .set_key =
          [](uint32_t key) {
            remote_key.store(key);
            joy_key.store(key);
          },
      .press_select = [] { select_key.store(true); },
      .set_button = [](bool down) { stick_button_edge(down); },
      .screen_name = [] { return active_screen_name(); },
  });

  // loop forever
  while (true) {
    std::this_thread::sleep_for(1s);
  }
  //! [m5stack tab5 example]
}

static bool load_audio(size_t &out_size, size_t &out_sample_rate) {
  // if the audio_bytes vector is already populated, return the size
  if (audio_bytes.size() > 0) {
    return true;
  }

  // load the audio data. these are configured in the CMakeLists.txt file

  extern const uint8_t click_wav_start[] asm("_binary_click_wav_start");
  extern const uint8_t click_wav_end[] asm("_binary_click_wav_end");
  audio_bytes = std::vector<uint8_t>(click_wav_start, click_wav_end);
  // ensure we have at least a wav header
  if (audio_bytes.size() < 44) {
    audio_bytes.clear();
    return false;
  }
  // get the sample rate from the wav header (bytes 24-27)
  uint32_t sample_rate = *(reinterpret_cast<const uint32_t *>(&audio_bytes[24]));
  // set the audio sample rate accordingly
  // decode the wav file header (first 44 bytes) and remove it
  if (audio_bytes.size() > 44) {
    audio_bytes.erase(audio_bytes.begin(), audio_bytes.begin() + 44);
  }
  out_size = audio_bytes.size();
  out_sample_rate = sample_rate;
  return true;
}

static void click_now(espp::M5StackTab5 &tab5) {
  if (audio_bytes.size() > 0) {
    tab5.play_audio(audio_bytes);
  }
}

// The click: a touch landing, the stick button selecting, a hold completing.
// Silent with UI Settings "Sounds" off.
static void play_click(espp::M5StackTab5 &tab5) {
  if (sounds_on.load()) {
    click_now(tab5);
  }
}

// "Can't do that": the click twice, kRefusalGapMs apart. One click is a touch
// landing, so two in quick succession reads as a no. Played when a greyed
// control is pressed and when a warning or error banner comes up. A greyed
// press that also raises a banner is one refusal, not two, so a second within
// kRefusalQuietMs is dropped.
//
// The audio queue holds about one click's worth, so the second is queued by a
// one-shot timer rather than appended now. LVGL task, or under lvgl_mutex.
static constexpr uint32_t kRefusalGapMs = 110;
static constexpr uint32_t kRefusalQuietMs = 400;

//
// `warning` is a banner coming up. Sounds off silences the rest -- a greyed
// press is still felt -- but never a warning or an error.
static void play_refusal(bool warning) {
  if (!warning && !sounds_on.load()) {
    return;
  }
  static bool played = false;
  static uint32_t last_ms = 0;
  if (played && lv_tick_elaps(last_ms) < kRefusalQuietMs) {
    return;
  }
  played = true;
  last_ms = lv_tick_get();
  click_now(espp::M5StackTab5::get());
  lv_timer_t *second = lv_timer_create([](lv_timer_t *) { click_now(espp::M5StackTab5::get()); },
                                       kRefusalGapMs, nullptr);
  lv_timer_set_repeat_count(second, 1);
}

// A refused press: the DRV2605's double click, which says the same by touch.
static void refusal_feedback() {
  haptic_play(espp::Drv2605::Waveform::DOUBLE_CLICK, 1);
  play_refusal();
}
