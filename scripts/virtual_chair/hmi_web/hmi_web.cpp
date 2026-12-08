// hmi_web.cpp: the joystick's ProtoBOB screens in a browser -- the virtual chair's virtual
// joystick (scripts/virtual_chair).
//
// The screens are the real ones: components/ui (the SquareLine export) and main/protobob.cpp,
// unmodified, on LVGL 9.5, compiled to WebAssembly. What is re-implemented is main.cpp's
// layer around them, ported function by function and under the same names, so each can be
// checked against its original:
//
//   - the Locked screen: the unlock hold (stick forward, 0.5 s grace + 1 s fill), the ring,
//     the shackle, the refusal banner (entry_refused_panel_observer and its fill_* helpers)
//   - ProtoBOB: protobob_ready / release / brake / follow_state / enable / drive_off / open /
//     blocked / notice / poll_cb, as main.cpp has them
//   - the ENABLE request and its answer window (drive_request_enter, drive_wait_poll)
//   - the stick: its dead zones (espp::Joystick: circular 0.10 + range 0.05, twist ~0.05),
//     the stick key (sensitivity 9), stick_wait_centre and the drive gate
//     (nav_update_stick_gate), XYTwist every 33 ms; the top button = brake
//   - the band (mcb_status_label_observer), the RTPS label, the clock, speed and the
//     Manual / Assist / Auto buttons
//
// Left out: the menu (the burger key does what it does in ProtoBOB -- brakes on -- but the
// menu itself does not open), Skunk Works (ProtoBOB is always on here; its Seat while driving
// switch is the panel's checkbox: hmi_seat_while_driving), focus navigation by the stick,
// sounds and haptics, the e-stop, push assist and AUTONOMOUS.
//
// The link: every message main.cpp would publish goes out through an imported JS function
// (js_*), and JS feeds the replies back in (hmi_mib / hmi_base / hmi_seat). JS carries them to
// and from virtual_chair.py over HTTP.
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <optional>
#include <string>

#include "lvgl.h"
#include "ui.h"

#include "base_message.hpp"
#include "hmi_rtps_spec.hpp"
#include "protobob.hpp"

#define WASM_EXPORT(name) extern "C" __attribute__((export_name(#name)))
#define WASM_IMPORT(name) __attribute__((import_module("env"), import_name(#name)))

extern "C" {
WASM_IMPORT(js_xytwist) void js_xytwist(float x, float y, float twist, int buttons);
WASM_IMPORT(js_drive) void js_drive(int request, int profile, int push_assist);
WASM_IMPORT(js_base_command) void js_base_command(int action, int seq);
WASM_IMPORT(js_base_pose) void js_base_pose(int pose, int height_in, int seq);
WASM_IMPORT(js_seat_move) void js_seat_move(int kind, int seq, int x_mm, int y_mm, int swivel_ddeg);
WASM_IMPORT(js_feedback) void js_feedback(int kind); // 1 = a hold completed, 2 = refused
}

// =============================================================================================
// The panel: 720 x 1280, RGB565 as on the Tab5, converted to RGBA for the canvas.

static constexpr int kW = 720;
static constexpr int kH = 1280;
static uint16_t draw_buf[kW * 128];
static uint32_t frame[kW * kH]; // RGBA8888, what the canvas shows
static int32_t dirty[4] = {kW, kH, -1, -1}; // x1, y1, x2, y2 since the last hmi_frame_taken
static uint32_t now_ms = 0;
static int64_t esp_timer_get_time() { return static_cast<int64_t>(now_ms) * 1000; }

static void flush_cb(lv_display_t *d, const lv_area_t *a, uint8_t *px) {
  const uint16_t *src = reinterpret_cast<const uint16_t *>(px);
  for (int32_t y = a->y1; y <= a->y2; y++) {
    uint32_t *dst = &frame[y * kW + a->x1];
    for (int32_t x = a->x1; x <= a->x2; x++) {
      const uint16_t p = *src++;
      const uint32_t r = ((p >> 11) & 0x1f) * 255 / 31;
      const uint32_t g = ((p >> 5) & 0x3f) * 255 / 63;
      const uint32_t b = (p & 0x1f) * 255 / 31;
      *dst++ = r | (g << 8) | (b << 16) | 0xff000000u;
    }
  }
  dirty[0] = std::min(dirty[0], a->x1);
  dirty[1] = std::min(dirty[1], a->y1);
  dirty[2] = std::max(dirty[2], a->x2);
  dirty[3] = std::max(dirty[3], a->y2);
  lv_display_flush_ready(d);
}

static int32_t touch_x = 0, touch_y = 0;
static bool touch_down = false;
static void touch_read_cb(lv_indev_t *, lv_indev_data_t *data) {
  data->point.x = touch_x;
  data->point.y = touch_y;
  data->state = touch_down ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
}

// =============================================================================================
// main.cpp's subjects and state (only those the ported code reads)

enum class RtpsLinkState { ETH_FAILED, LINK_DOWN, NO_IP, NO_PEER, CONNECTED }; // rtps_comms.hpp

static lv_subject_t locked_subject;
static lv_subject_t mib_state_subject;
static lv_subject_t rtps_link_subject;
static lv_subject_t rtps_blink_subject;
static lv_subject_t drive_text_subject;
static lv_subject_t state_text_subject;
static lv_subject_t error_text_subject;
static lv_subject_t error_footer_subject;
static lv_subject_t speed_tenths_subject;
static lv_subject_t drive_profile_subject;
static lv_subject_t estop_subject;
static lv_subject_t estop_latch_fresh_subject;
static lv_subject_t entry_refused_subject;
static lv_subject_t clock_subject;
static char drive_text_buf[rammp::kErrorTextLen], drive_text_prev[rammp::kErrorTextLen];
static char state_text_buf[rammp::kErrorTextLen], state_text_prev[rammp::kErrorTextLen];
static char error_text_buf[rammp::kErrorTextLen], error_text_prev[rammp::kErrorTextLen];
static char error_footer_buf[rammp::kErrorFooterLen], error_footer_prev[rammp::kErrorFooterLen];
static char clock_buf[8], clock_prev[8];

enum : int32_t { kEStopNone = 0 };
static constexpr bool protobob_on = true; // Skunk Works > ProtoBOB, always on here
static lv_obj_t *ui_ProtoBobScreen = nullptr;
static lv_obj_t *nav_menu_open = nullptr; // the menu never opens here
static bool nav_menu_on_arrival = false;

static rammp::DriveProfile drive_profile_published = rammp::DriveProfile::NORMAL;
static rammp::BaseStatus base_status;
static int64_t base_status_us = 0;
static constexpr int64_t kBaseStatusStaleUs = 1'000'000;
static int64_t mib_heard_us = -10'000'000; // the last MibStatus (the link's liveness)

// The stick, as the ADC task keeps it (here: hmi_stick)
static float stick_x = 0, stick_y = 0, stick_z = 0;
static bool seat_while_driving = true; // main.cpp: Skunk Works > Seat while driving (seatdrive.txt)
static bool joy_button_pressed = false;
static bool button_takes_over = false;
static uint32_t joy_key = 0;
static bool stick_drives = false;
static bool stick_wait_centre = false;

static void haptic_click() { js_feedback(1); }
static void refusal_feedback() { js_feedback(2); }

static bool base_status_fresh() {
  return base_status_us != 0 && esp_timer_get_time() - base_status_us < kBaseStatusStaleUs;
}

// rtps_comms.cpp's publishers, to JS
static bool rtps_comms_publish_drive(rammp::DriveRequest request, rammp::DriveProfile profile,
                                     bool push_assist) {
  js_drive(static_cast<int>(request), static_cast<int>(profile), push_assist ? 1 : 0);
  return true;
}
static bool rtps_comms_publish_base_command(rammp::BaseAction action, uint8_t seq) {
  js_base_command(static_cast<int>(action), seq);
  return true;
}
static bool rtps_comms_publish_base_pose(rammp::BasePose pose, uint8_t height_in, uint8_t seq) {
  js_base_pose(static_cast<int>(pose), height_in, seq);
  return true;
}
static bool rtps_comms_publish_seat_move(const rammp::SeatMoveCommand &cmd) {
  js_seat_move(static_cast<int>(cmd.kind), cmd.seq, cmd.x_mm, cmd.y_mm, cmd.swivel_ddeg);
  return true;
}

// =============================================================================================
// main.cpp: the band, the RTPS label, speed, the drive profile buttons, the clock

enum class StatusKind { kDriveStatus, kState };
static StatusKind kDriveStatusKind = StatusKind::kDriveStatus;
static StatusKind kStateKind = StatusKind::kState;
static constexpr uint32_t kStatusOrange = 0xFF8C00;
static constexpr const char *kStatusUnknownText = "---";

static void mcb_status_label_observer(lv_observer_t *observer, lv_subject_t *) {
  lv_obj_t *label = lv_observer_get_target_obj(observer);
  const auto kind = *static_cast<const StatusKind *>(lv_observer_get_user_data(observer));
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
  if (kind == StatusKind::kDriveStatus) {
    const bool unlocked = lv_subject_get_int(&locked_subject) == 0 && connected;
    if (connected && state == rammp::MibSystemState::AUTONOMOUS) {
      show("AUTONOMOUS", ok);
    } else if (connected && state == rammp::MibSystemState::PUSH_ASSIST) {
      show("PUSH ASSIST", ok);
    } else if (unlocked && protobob_on) {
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
  if (!connected) {
    show(kStatusUnknownText, muted);
    return;
  }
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
    show(overridden ? override_text : "STARTING", muted);
    return;
  case rammp::MibSystemState::ERROR:
    show(overridden ? override_text : "ERROR", alert);
    return;
  case rammp::MibSystemState::ESTOP:
    show(overridden ? override_text : "E-STOP", alert);
    return;
  default:
    show(overridden ? override_text : kStatusUnknownText, muted);
    return;
  }
}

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
  lv_subject_add_observer_obj(&rtps_link_subject, mcb_status_label_observer, drive_label,
                              &kDriveStatusKind);
  lv_subject_add_observer_obj(&rtps_link_subject, mcb_status_label_observer, state_label,
                              &kStateKind);
  lv_subject_add_observer_obj(&drive_text_subject, mcb_status_label_observer, drive_label,
                              &kDriveStatusKind);
  lv_subject_add_observer_obj(&state_text_subject, mcb_status_label_observer, state_label,
                              &kStateKind);
  lv_subject_add_observer_obj(&locked_subject, mcb_status_label_observer, drive_label,
                              &kDriveStatusKind);
}

static void rtps_label_observer(lv_observer_t *observer, lv_subject_t *) {
  lv_obj_t *label = lv_observer_get_target_obj(observer);
  const auto state = static_cast<RtpsLinkState>(lv_subject_get_int(&rtps_link_subject));
  uint32_t color = ui_get_theme_value(_ui_theme_color_alert);
  bool blink = false;
  switch (state) {
  case RtpsLinkState::ETH_FAILED:
  case RtpsLinkState::LINK_DOWN:
    color = ui_get_theme_value(_ui_theme_color_alert);
    break;
  case RtpsLinkState::NO_IP:
    color = kStatusOrange;
    break;
  case RtpsLinkState::NO_PEER:
    color = kStatusOrange;
    blink = true;
    break;
  case RtpsLinkState::CONNECTED:
    color = ui_get_theme_value(_ui_theme_color_ok);
    break;
  }
  lv_obj_set_style_text_color(label, lv_color_hex(color), LV_PART_MAIN);
  const bool visible = !blink || lv_subject_get_int(&rtps_blink_subject) != 0;
  lv_obj_set_style_text_opa(label, visible ? LV_OPA_COVER : LV_OPA_TRANSP, LV_PART_MAIN);
}

static void bind_rtps_label(lv_obj_t *bar) {
  if (bar == nullptr) {
    return;
  }
  lv_obj_t *label = ui_comp_get_child(bar, UI_COMP_TOPBAR_RTPS);
  lv_subject_add_observer_obj(&rtps_link_subject, rtps_label_observer, label, nullptr);
  lv_subject_add_observer_obj(&rtps_blink_subject, rtps_label_observer, label, nullptr);
}

static void bind_clock_label(lv_obj_t *bar) {
  if (bar != nullptr) {
    lv_label_bind_text(ui_comp_get_child(bar, UI_COMP_TOPBAR_CLOCK), &clock_subject, nullptr);
  }
}

static void speed_label_observer(lv_observer_t *observer, lv_subject_t *subject) {
  const int tenths =
      static_cast<int>(std::clamp<int32_t>(lv_subject_get_int(subject), 0, rammp::kSpeedMaxTenths));
  lv_label_set_text_fmt(lv_observer_get_target_obj(observer), "%d.%d", tenths / 10, tenths % 10);
}

static int32_t speed_display_tenths(float mps) {
  if (!std::isfinite(mps) || mps <= 0.0f) {
    return 0;
  }
  const auto tenths = std::lround(mps * rammp::kMphPerMps * 10.0f);
  return static_cast<int32_t>(std::clamp<long>(tenths, 0, rammp::kSpeedMaxTenths));
}

// main.cpp: nav_mirror_states -- pressed / checked reach every layer of a control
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

static rammp::DriveProfile kProfileHigh = rammp::DriveProfile::HIGH;
static rammp::DriveProfile kProfileLow = rammp::DriveProfile::LOW;
static rammp::DriveRequest drive_request = rammp::DriveRequest::DISABLE;

static void drive_publish() {
  rtps_comms_publish_drive(drive_request, drive_profile_published, false);
}
static void drive_ask(rammp::DriveRequest request) {
  drive_request = request;
  drive_publish();
}

static void drive_profile_click_cb(lv_event_t *e) {
  const auto *mode = static_cast<const rammp::DriveProfile *>(lv_event_get_user_data(e));
  drive_profile_published = *mode;
  drive_publish();
}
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
  nav_mirror_states(button);
  lv_subject_add_observer_obj(&drive_profile_subject, drive_mode_button_observer, button, mode);
}

// =============================================================================================
// main.cpp: the refusal banner on the Locked screen

static constexpr uint32_t kDriveRefusedShowMs = 3000;
enum : int32_t {
  kRefusedNone = 0,
  kRefusedDrive = 1,
  kRefusedSeat = 2,
  kRefusedDriveNotGranted = 3,
  kRefusedDriveStopped = 4,
  kRefusedExit = 5,
  kRefusedDriveLost = 6,
  kRefusedDriveMenu = 7,
  kRefusedPushAssist = 8,
};
static lv_timer_t *entry_refused_timer = nullptr;

static bool drive_start_stick() { return true; } // UI Settings "Start driving": Stick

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
  return {"", ""};
}

static void fill_drive_blocked_panel(lv_obj_t *panel, const char *link_title,
                                     const char *mcb_title) {
  lv_obj_t *title = ui_comp_get_child(panel, UI_COMP_ERRORBANNER_BANNERTITLE);
  lv_obj_t *body = ui_comp_get_child(panel, UI_COMP_ERRORBANNER_BANNERBOX_BANNERMESSAGE);
  lv_obj_t *footer = ui_comp_get_child(panel, UI_COMP_ERRORBANNER_BANNERBOX_BANNERFOOTER);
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

static bool mcb_ready() {
  const auto state = static_cast<rammp::MibSystemState>(lv_subject_get_int(&mib_state_subject));
  return lv_subject_get_int(&estop_subject) == kEStopNone &&
         static_cast<RtpsLinkState>(lv_subject_get_int(&rtps_link_subject)) ==
             RtpsLinkState::CONNECTED &&
         (state == rammp::MibSystemState::IDLE || state == rammp::MibSystemState::ENABLED ||
          state == rammp::MibSystemState::SHARED);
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

static bool fill_mib_mode_panel(lv_obj_t *panel) {
  const auto mode = mib_mode();
  if (!mode) {
    return false;
  }
  switch (*mode) {
  case rammp::MibSystemState::ESTOP:
    fill_mib_reason_panel(panel, rammp::kHmiEStopTitle, rammp::kHmiMibEStopText,
                          rammp::kHmiEStopFooter);
    break;
  case rammp::MibSystemState::PUSH_ASSIST:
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

static void banner_show(lv_obj_t *panel, bool up) {
  const bool was_up = !lv_obj_has_flag(panel, LV_OBJ_FLAG_HIDDEN);
  if (up) {
    lv_obj_remove_flag(panel, LV_OBJ_FLAG_HIDDEN);
  } else {
    lv_obj_add_flag(panel, LV_OBJ_FLAG_HIDDEN);
  }
  if (up && !was_up && lv_obj_get_screen(panel) == lv_screen_active()) {
    refusal_feedback(); // play_refusal(true)
  }
}

static void entry_refused_panel_observer(lv_observer_t *observer, lv_subject_t *) {
  lv_obj_t *panel = lv_observer_get_target_obj(observer);
  auto shown = [panel](bool up) {
    banner_show(panel, up);
    if (panel == ui_ErrorBanner2) {
      for (lv_obj_t *art : {ui_LockRing, ui_Shackle, ui_LockBody, ui_LockKeyhole}) {
        if (up) {
          lv_obj_add_flag(art, LV_OBJ_FLAG_HIDDEN);
        } else {
          lv_obj_remove_flag(art, LV_OBJ_FLAG_HIDDEN);
        }
      }
    }
  };
  if (fill_mib_mode_panel(panel)) {
    shown(true);
    return;
  }
  const int32_t refused = lv_subject_get_int(&entry_refused_subject);
  if (refused == kRefusedNone || refused == kRefusedExit) {
    shown(false);
    return;
  }
  if (refused == kRefusedDriveNotGranted || refused == kRefusedDriveStopped) {
    const bool stopped = refused == kRefusedDriveStopped;
    const char *const stopped_footer =
        drive_start_stick() ? rammp::kHmiDriveStoppedPushFooter : rammp::kHmiDriveStoppedFooter;
    fill_mib_reason_panel(panel,
                          stopped ? rammp::kHmiDriveStoppedTitle : rammp::kHmiDriveNotGrantedTitle,
                          stopped ? rammp::kHmiDriveStoppedText : rammp::kHmiDriveNotGrantedText,
                          stopped ? stopped_footer : rammp::kHmiDriveNotGrantedFooter);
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
  lv_obj_set_style_bg_opa(panel, LV_OPA_COVER, LV_PART_MAIN); // keep_overlay_fill
  lv_subject_add_observer_obj(&entry_refused_subject, entry_refused_panel_observer, panel, nullptr);
  for (lv_subject_t *subject : {&estop_subject, &estop_latch_fresh_subject, &rtps_link_subject,
                                &mib_state_subject, &error_text_subject, &error_footer_subject}) {
    lv_subject_add_observer_obj(subject, entry_refused_panel_observer, panel, nullptr);
  }
}

static void entry_refused_clear() {
  lv_timer_pause(entry_refused_timer);
  lv_subject_set_int(&entry_refused_subject, 0);
}
static void entry_refused_timer_cb(lv_timer_t *) { entry_refused_clear(); }
static void entry_refused_show(int32_t which, uint32_t show_ms) {
  lv_subject_set_int(&entry_refused_subject, which);
  lv_timer_set_period(entry_refused_timer, show_ms);
  lv_timer_reset(entry_refused_timer);
  lv_timer_resume(entry_refused_timer);
}

// =============================================================================================
// main.cpp: the unlock hold and the lock

static constexpr uint32_t kHoldMs = 1000;
static constexpr uint32_t kBarGraceMs = 500;
static constexpr int32_t kHoldMax = 100;
static constexpr uint32_t kUnlockAdvanceMs = 1000;
static constexpr uint32_t kHoldPollMs = 33;
static constexpr int32_t kShackleRisePx = 30;
static constexpr uint32_t kRingSpinMs = 900;
static constexpr int32_t kRingWaitArc = 25;
static constexpr uint32_t kUnlockDissolveMs = 280;

static bool joy_up_armed = true;

struct HoldGesture {
  lv_subject_t progress{};
  bool *armed;
  bool (*is_held)();
  bool (*applies)();
  void (*completed)();
  uint32_t grace_ms = 0;
  bool holding = false;
};

static void hold_anim_exec_cb(void *var, int32_t value) {
  lv_subject_set_int(&static_cast<HoldGesture *>(var)->progress, value);
}
static void hold_reset(HoldGesture *g) {
  lv_anim_delete(g, hold_anim_exec_cb);
  lv_subject_set_int(&g->progress, 0);
}
static void hold_anim_completed_cb(lv_anim_t *a) {
  auto *g = static_cast<HoldGesture *>(lv_anim_get_user_data(a));
  *g->armed = false;
  g->holding = false;
  hold_reset(g);
  haptic_click();
  g->completed();
}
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
  lv_anim_set_delay(&a, g->grace_ms);
  lv_anim_set_completed_cb(&a, hold_anim_completed_cb);
  lv_anim_start(&a);
}

static bool joy_up_held() { return joy_key == LV_KEY_UP; }
static bool drive_start_held() { return joy_up_held(); }

static lv_timer_t *unlock_advance_timer = nullptr;
static bool lock_waiting = false;
static int32_t shackle_rest_y = 0;
static int32_t shackle_rest_h = 0;

static void protobob_open();
static void nav_update_stick_gate();

static void unlock_advance_cb(lv_timer_t *) {
  unlock_advance_timer = nullptr;
  protobob_open();
}
static void ring_spin_cb(void *ring, int32_t angle) {
  lv_arc_set_rotation(static_cast<lv_obj_t *>(ring), angle);
}
static void lock_visual_rest() {
  lock_waiting = false;
  lv_anim_delete(ui_LockRing, ring_spin_cb);
  lv_arc_set_rotation(ui_LockRing, 270);
  lv_arc_set_value(ui_LockRing, 0);
  lv_obj_set_y(ui_Shackle, shackle_rest_y);
  lv_obj_set_height(ui_Shackle, shackle_rest_h);
}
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
static void lock_ring_hold_observer(lv_observer_t *, lv_subject_t *subject) {
  if (!lock_waiting && lv_subject_get_int(&locked_subject) != 0) {
    lv_arc_set_value(ui_LockRing, lv_subject_get_int(subject));
  }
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

static bool protobob_ready();
static void protobob_release();
static bool drive_gate_ready() { return protobob_on ? protobob_ready() : mcb_ready(); }
static bool unlock_applies() {
  return lv_subject_get_int(&locked_subject) != 0 && !lock_waiting &&
         lv_screen_active() == ui_LockedScreen && nav_menu_open == nullptr && drive_gate_ready();
}

static void activate_drive() {
  if (lv_subject_get_int(&locked_subject) == 0 || lock_waiting) {
    return;
  }
  protobob_release(); // ProtoBOB: the hold releases the brakes; ENABLE is a button
}

static HoldGesture unlock_stick_gesture{
    .armed = &joy_up_armed,
    .is_held = joy_up_held,
    .applies = [] { return drive_start_stick() && unlock_applies(); },
    .completed = [] { activate_drive(); },
    .grace_ms = kBarGraceMs,
};

static void entry_refusal_poll() {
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
    refused_this_press = true;
    entry_refused_show(page, kDriveRefusedShowMs);
    refusal_feedback();
  } else if ((refused == kRefusedDrive && (refused != page || drive_gate_ready())) ||
             ((refused == kRefusedSeat || refused == kRefusedDriveLost ||
               refused == kRefusedDriveMenu) &&
              mcb_ready())) {
    entry_refused_clear();
  }
}

static void hold_poll_cb(lv_timer_t *) {
  entry_refusal_poll();
  hold_poll(&unlock_stick_gesture);
}

static void lock_open() {
  lock_waiting = false;
  lv_anim_delete(ui_LockRing, ring_spin_cb);
  lv_arc_set_rotation(ui_LockRing, 270);
  lv_arc_set_value(ui_LockRing, kHoldMax);
  lv_obj_set_y(ui_Shackle, shackle_rest_y - kShackleRisePx);
  lv_obj_set_height(ui_Shackle, shackle_rest_h + kShackleRisePx);
  haptic_click();
  set_locked(false);
}

// =============================================================================================
// main.cpp: the ENABLE request and its answer window

static constexpr int64_t kDriveAnswerUs =
    std::chrono::duration_cast<std::chrono::microseconds>(rammp::kMibStatusPeriod +
                                                          std::chrono::milliseconds{250})
        .count();
static constexpr int64_t kDriveWaitUs =
    std::chrono::duration_cast<std::chrono::microseconds>(rammp::kMibStatusTimeout).count();
static int64_t drive_wait_until_us = 0;
static int64_t drive_wait_warn_us = 0;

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

// =============================================================================================
// main.cpp: ProtoBOB

static constexpr int kBaseCommandRepeats = 3;
static constexpr int64_t kProtoBobReleaseUs = 4'000'000;
static constexpr int64_t kProtoBobBrakeConfirmUs = 1'000'000;
static constexpr int64_t kSeatStatusStaleUs = kBaseStatusStaleUs;

static rammp::SeatMoveStatus seat_status;
static int64_t seat_status_us = 0;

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
  base_command_send();
}

static int64_t protobob_release_until_us = 0;
static bool protobob_brake_asked = false;
static bool protobob_brake_then_menu = false;
static int64_t protobob_brake_sent_us = 0;
static int64_t protobob_brake_resent_us = 0;

static bool rtps_connected() {
  return static_cast<RtpsLinkState>(lv_subject_get_int(&rtps_link_subject)) ==
         RtpsLinkState::CONNECTED;
}
static rammp::MibSystemState mib_state() {
  return static_cast<rammp::MibSystemState>(lv_subject_get_int(&mib_state_subject));
}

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
  stick_wait_centre = true;
  lock_visual_wait();
  base_command(rammp::BaseAction::RELEASE_BRAKES);
  protobob_release_until_us = esp_timer_get_time() + kProtoBobReleaseUs;
}

static void protobob_brake(bool then_menu) {
  protobob::release_all();
  drive_wait_until_us = 0;
  drive_wait_warn_us = 0;
  drive_ask(rammp::DriveRequest::DISABLE);
  base_command(rammp::BaseAction::ENGAGE_BRAKES);
  if (!protobob_brake_asked) {
    protobob_brake_sent_us = esp_timer_get_time();
  }
  protobob_brake_asked = true;
  protobob_brake_then_menu = protobob_brake_then_menu || then_menu;
  protobob_brake_resent_us = esp_timer_get_time();
  haptic_click();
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
    drive_wait_until_us = 0;
    drive_wait_warn_us = 0;
  }
  if (locked && (released || driving)) {
    protobob_release_until_us = 0;
    protobob_brake_asked = false;
    protobob_brake_then_menu = false;
    lock_open();
    return;
  }
  if (!locked && fresh && !released && !releasing && !driving) {
    const bool asked = protobob_brake_asked;
    nav_menu_on_arrival = asked && protobob_brake_then_menu; // (the menu does not open here)
    protobob_brake_asked = false;
    protobob_brake_then_menu = false;
    set_locked(true);
    if (!asked) {
      entry_refused_show(kRefusedDriveStopped, kDriveRefusedShowMs);
    }
    return;
  }
  if (locked && lock_waiting && protobob_release_until_us != 0 &&
      esp_timer_get_time() >= protobob_release_until_us) {
    protobob_release_until_us = 0;
    lock_visual_rest();
    entry_refused_show(kRefusedDriveNotGranted, kDriveRefusedShowMs);
    refusal_feedback();
  }
}

static void drive_screen_follow_state() { protobob_follow_state(); }

static void drive_wait_poll() {
  drive_screen_follow_state();
  nav_update_stick_gate();
  const int64_t now = esp_timer_get_time();
  if (drive_wait_warn_us != 0 && now >= drive_wait_warn_us) {
    drive_wait_warn_us = 0;
    entry_refused_show(kRefusedDriveNotGranted, kDriveRefusedShowMs);
  }
  if (drive_wait_until_us == 0 || now < drive_wait_until_us) {
    return;
  }
  drive_wait_until_us = 0;
  drive_ask(rammp::DriveRequest::DISABLE);
}

static void protobob_enable() {
  if (!mcb_ready() || mib_state() != rammp::MibSystemState::IDLE) {
    refusal_feedback();
    return;
  }
  stick_wait_centre = true;
  drive_request_enter();
}

static void protobob_drive_off() {
  drive_wait_until_us = 0;
  drive_wait_warn_us = 0;
  drive_ask(rammp::DriveRequest::DISABLE);
}

// main.cpp: nav_key_cb, its ProtoBOB branch -- the brakes go on first (the menu would follow)
static void protobob_key_cb(lv_event_t *) {
  if (ui_ProtoBobScreen != nullptr && lv_screen_active() == ui_ProtoBobScreen &&
      lv_subject_get_int(&locked_subject) == 0) {
    protobob_brake(true);
  }
}
static void locked_key_cb(lv_event_t *) { refusal_feedback(); } // the menu: not here

static void protobob_open() {
  if (ui_ProtoBobScreen == nullptr) {
    protobob::Hooks hooks;
    hooks.enable = protobob_enable;
    hooks.drive_off = protobob_drive_off;
    hooks.brake = [] { protobob_brake(false); };
    hooks.publish_base_pose = rtps_comms_publish_base_pose;
    hooks.publish_seat_move = rtps_comms_publish_seat_move;
    hooks.refused = refusal_feedback;
    hooks.confirmed = haptic_click;
    const protobob::Screen s = protobob::create(hooks);
    ui_ProtoBobScreen = s.screen;
    bind_status_panel(s.band);
    bind_rtps_label(s.top_bar);
    bind_clock_label(s.top_bar);
    if (s.clock != nullptr) {
      lv_label_bind_text(s.clock, &clock_subject, nullptr);
    }
    nav_mirror_states(s.key);
    lv_obj_add_event_cb(s.key, protobob_key_cb, LV_EVENT_CLICKED, nullptr);
    lv_subject_add_observer_obj(&speed_tenths_subject, speed_label_observer, s.speed_value,
                                nullptr);
    bind_drive_profile_button(s.mode_buttons[0], &kProfileLow);  // Slow
    bind_drive_profile_button(s.mode_buttons[1], &kProfileHigh); // Fast
  }
  // main.cpp: Slow / Fast only, a chair at NORMAL is asked for Slow
  if (static_cast<rammp::DriveProfile>(lv_subject_get_int(&drive_profile_subject)) ==
      rammp::DriveProfile::NORMAL) {
    drive_profile_published = rammp::DriveProfile::LOW;
    drive_publish();
  }
  if (lv_screen_active() != ui_ProtoBobScreen) {
    lv_screen_load_anim(ui_ProtoBobScreen, LV_SCREEN_LOAD_ANIM_FADE_ON, kUnlockDissolveMs, 0,
                        false);
  }
}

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

static void protobob_poll_cb(lv_timer_t *) {
  base_command_send();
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
  in.stick_moved = stick_x != 0.0f || stick_y != 0.0f || stick_z != 0.0f; // the ADC task's stick_off_centre
  if (!in.can_move && in.blocked == nullptr && protobob_brake_asked) {
    in.blocked = "Braking";
  }
  in.base_fresh = base_status_fresh();
  in.base = &base_status;
  in.seat_fresh = seat_status_us != 0 && now - seat_status_us < kSeatStatusStaleUs;
  in.seat = &seat_status;
  protobob::tick(in);
}

// main.cpp: nav_update_stick_gate (the Drive screen does not exist here: ProtoBOB only)
static void nav_update_stick_gate() {
  const auto mib = static_cast<rammp::MibSystemState>(lv_subject_get_int(&mib_state_subject));
  const bool protobob_drives = ui_ProtoBobScreen != nullptr &&
                               lv_screen_active() == ui_ProtoBobScreen &&
                               (mib == rammp::MibSystemState::ENABLED ||
                                mib == rammp::MibSystemState::SHARED);
  stick_drives = lv_subject_get_int(&locked_subject) == 0 && protobob_drives &&
                 nav_menu_open == nullptr;
}

// main.cpp: stick_button_edge -- the top button is the brake whenever the brakes are off
static void stick_button_edge(bool active) {
  joy_button_pressed = active;
  if (active) {
    button_takes_over = false;
    if (protobob_on && lv_subject_get_int(&locked_subject) == 0) {
      protobob_brake(false);
      button_takes_over = true;
    }
  }
}

// main.cpp: rtps_poll_cb, the parts used here (every 250 ms)
static constexpr uint32_t kRtpsPollMs = 250;
static void rtps_poll_cb(lv_timer_t *) {
  const int64_t timeout_us =
      std::chrono::duration_cast<std::chrono::microseconds>(rammp::kMibStatusTimeout).count();
  const RtpsLinkState state = esp_timer_get_time() - mib_heard_us < timeout_us
                                  ? RtpsLinkState::CONNECTED
                                  : RtpsLinkState::NO_PEER;
  if (lv_subject_get_int(&rtps_link_subject) != static_cast<int32_t>(state)) {
    lv_subject_set_int(&rtps_link_subject, static_cast<int32_t>(state));
  }
  static uint32_t ticks = 0;
  lv_subject_set_int(&rtps_blink_subject, static_cast<int32_t>((++ticks / 2) & 1u));
  drive_wait_poll();
}

// The ADC task's half (app_main): the stick key, stick_wait_centre, and XYTwist every 33 ms
static constexpr uint32_t kAdcUpdateMs = 33;
static void adc_cb(lv_timer_t *) {
  const int level = 9; // UI Settings stick sensitivity, the default
  const float kKeyEngage = 0.30f - (level - 1) * (0.29f / 9.0f);
  const float kKeyRelease = kKeyEngage * 0.5f;
  static bool engaged = false;
  const float mag = std::max(std::abs(stick_x), std::abs(stick_y));
  if (mag > kKeyEngage) {
    engaged = true;
  } else if (mag < kKeyRelease) {
    engaged = false;
  }
  if (!engaged) {
    joy_key = 0;
  } else if (std::abs(stick_x) >= std::abs(stick_y)) {
    joy_key = stick_x > 0 ? LV_KEY_RIGHT : LV_KEY_LEFT;
  } else {
    joy_key = stick_y > 0 ? LV_KEY_UP : LV_KEY_DOWN;
  }
  if (stick_x == 0.0f && stick_y == 0.0f) {
    stick_wait_centre = false;
  }
  const bool neutral = !stick_drives || stick_wait_centre;
  js_xytwist(neutral ? 0.0f : stick_x, neutral ? 0.0f : stick_y, neutral ? 0.0f : stick_z,
             joy_button_pressed ? static_cast<int>(rammp::Buttons::JOYSTICK)
                                : static_cast<int>(rammp::Buttons::NONE));
}

// =============================================================================================
// JS side

static char strbuf[4][160]; // strings handed in from JS (hmi_strbuf), NUL-terminated

WASM_EXPORT(hmi_strbuf) char *hmi_strbuf(int i) { return strbuf[std::clamp(i, 0, 3)]; }
WASM_EXPORT(hmi_frame) uint32_t *hmi_frame() { return frame; }
WASM_EXPORT(hmi_dirty) int32_t *hmi_dirty() { return dirty; }
WASM_EXPORT(hmi_frame_taken) void hmi_frame_taken() {
  dirty[0] = kW;
  dirty[1] = kH;
  dirty[2] = -1;
  dirty[3] = -1;
}

WASM_EXPORT(hmi_init) void hmi_init() {
  lv_init();
  lv_tick_set_cb([]() -> uint32_t { return now_ms; });
  lv_display_t *d = lv_display_create(kW, kH);
  lv_display_set_color_format(d, LV_COLOR_FORMAT_RGB565);
  lv_display_set_buffers(d, draw_buf, nullptr, sizeof(draw_buf), LV_DISPLAY_RENDER_MODE_PARTIAL);
  lv_display_set_flush_cb(d, flush_cb);
  lv_indev_t *touch = lv_indev_create();
  lv_indev_set_type(touch, LV_INDEV_TYPE_POINTER);
  lv_indev_set_read_cb(touch, touch_read_cb);

  lv_subject_init_int(&locked_subject, 1);
  lv_subject_init_int(&mib_state_subject, static_cast<int32_t>(rammp::MibSystemState::INITIALIZING));
  lv_subject_init_int(&rtps_link_subject, static_cast<int32_t>(RtpsLinkState::NO_PEER));
  lv_subject_init_int(&rtps_blink_subject, 0);
  lv_subject_init_string(&drive_text_subject, drive_text_buf, drive_text_prev, sizeof(drive_text_buf), "");
  lv_subject_init_string(&state_text_subject, state_text_buf, state_text_prev, sizeof(state_text_buf), "");
  lv_subject_init_string(&error_text_subject, error_text_buf, error_text_prev, sizeof(error_text_buf), "");
  lv_subject_init_string(&error_footer_subject, error_footer_buf, error_footer_prev,
                         sizeof(error_footer_buf), "");
  lv_subject_init_int(&speed_tenths_subject, 0);
  lv_subject_init_int(&drive_profile_subject, static_cast<int32_t>(rammp::DriveProfile::NORMAL));
  lv_subject_init_int(&estop_subject, kEStopNone);
  lv_subject_init_int(&estop_latch_fresh_subject, 0);
  lv_subject_init_string(&clock_subject, clock_buf, clock_prev, sizeof(clock_buf), "--:--");

  ui_init(); // the export's screens, the Boot screen first

  // the Locked screen, as app_main wires it
  bind_status_panel(ui_DriveBand1);
  bind_rtps_label(ui_TopBar1);
  bind_clock_label(ui_TopBar1);
  lv_subject_init_int(&entry_refused_subject, 0);
  entry_refused_timer = lv_timer_create(entry_refused_timer_cb, kDriveRefusedShowMs, nullptr);
  lv_timer_pause(entry_refused_timer);
  bind_entry_refused_panel(ui_ErrorBanner2);
  lv_label_set_text(ui_DriveHint, "Push & hold to release brakes"); // drive_hint_refresh
  lv_obj_add_event_cb(ui_MenuKey1, locked_key_cb, LV_EVENT_CLICKED, nullptr);
  nav_mirror_states(ui_MenuKey1);
  lv_obj_update_layout(ui_Shackle);
  shackle_rest_y = lv_obj_get_y(ui_Shackle);
  shackle_rest_h = lv_obj_get_height(ui_Shackle);
  lv_arc_set_range(ui_LockRing, 0, kHoldMax);
  lv_obj_remove_flag(ui_LockRing, LV_OBJ_FLAG_CLICKABLE);
  lv_subject_init_int(&unlock_stick_gesture.progress, 0);
  lv_subject_add_observer_obj(&unlock_stick_gesture.progress, lock_ring_hold_observer, ui_LockRing,
                              nullptr);

  lv_timer_create(hold_poll_cb, kHoldPollMs, nullptr);
  lv_timer_create(rtps_poll_cb, kRtpsPollMs, nullptr);
  lv_timer_create(protobob_poll_cb, protobob::kTickMs, nullptr);
  lv_timer_create(adc_cb, kAdcUpdateMs, nullptr);

  _ui_screen_change(&ui_LockedScreen, LV_SCREEN_LOAD_ANIM_NONE, 0, 0, &ui_LockedScreen_screen_init);
}

// Time moves on by `ms` (JS: the time since the last call), and LVGL runs.
WASM_EXPORT(hmi_step) void hmi_step(int ms) {
  ms = std::clamp(ms, 0, 200);
  while (ms > 0) {
    const int step = std::min(ms, 10);
    now_ms += step;
    ms -= step;
    lv_timer_handler();
  }
}

WASM_EXPORT(hmi_touch) void hmi_touch(int x, int y, int down) {
  touch_x = std::clamp(x, 0, kW - 1);
  touch_y = std::clamp(y, 0, kH - 1);
  touch_down = down != 0;
}

// The stick as read (-1..1 each, +y forward, +twist clockwise) and the top button. The dead
// zones are applied here, as espp::Joystick applies them to the calibrated axes.
WASM_EXPORT(hmi_stick) void hmi_stick(float x, float y, float twist, int button) {
  constexpr float kStickCenterDeadzoneRadius = 0.10f; // main.cpp
  constexpr float kStickRangeDeadzone = 0.05f;
  constexpr float kTwistDeadband = 0.05f; // ~60 mV of the pot's travel
  float r = std::hypot(x, y);
  if (r > 1.0f) {
    x /= r;
    y /= r;
    r = 1.0f;
  }
  if (r < kStickCenterDeadzoneRadius) {
    stick_x = stick_y = 0.0f;
  } else {
    const float scaled = std::min(
        1.0f, (r - kStickCenterDeadzoneRadius) / (1.0f - kStickCenterDeadzoneRadius - kStickRangeDeadzone));
    stick_x = x / r * scaled;
    stick_y = y / r * scaled;
  }
  const float tw = std::clamp(twist, -1.0f, 1.0f);
  stick_z = std::abs(tw) < kTwistDeadband ? 0.0f
                                          : std::copysign((std::abs(tw) - kTwistDeadband) / (1.0f - kTwistDeadband), tw);
  const bool pressed = button != 0;
  if (pressed != joy_button_pressed) {
    stick_button_edge(pressed);
  }
}

// MibStatus (rtps_comms_on_mib_status in app_main). Strings: hmi_strbuf 0 status_text,
// 1 error_message, 2 error_footer.
WASM_EXPORT(hmi_mib) void hmi_mib(int state, int profile, float speed) {
  mib_heard_us = esp_timer_get_time();
  if (lv_subject_get_int(&rtps_link_subject) != static_cast<int32_t>(RtpsLinkState::CONNECTED)) {
    lv_subject_set_int(&rtps_link_subject, static_cast<int32_t>(RtpsLinkState::CONNECTED));
  }
  lv_subject_set_int(&mib_state_subject, state);
  lv_subject_set_int(&drive_profile_subject, profile);
  lv_subject_set_int(&speed_tenths_subject, speed_display_tenths(speed));
  lv_subject_copy_string(&state_text_subject, strbuf[0]);
  static const std::string kNoError = rammp::MibStatus{}.error_message;
  lv_subject_copy_string(&error_text_subject, kNoError == strbuf[1] ? "" : strbuf[1]);
  lv_subject_copy_string(&error_footer_subject, strbuf[2]);
}

// BaseStatus (base_status_receive). hmi_strbuf 3: reason.
WASM_EXPORT(hmi_base) void hmi_base(int pose, int drive_mode, int move, int target,
                                    int target_height_in, int progress_pct, int height_in,
                                    int allowed, int seq, int brakes) {
  base_status.pose = static_cast<rammp::BasePose>(pose);
  base_status.drive_mode = static_cast<rammp::BaseDriveMode>(drive_mode);
  base_status.move = static_cast<rammp::BaseMoveState>(move);
  base_status.target = static_cast<rammp::BasePose>(target);
  base_status.target_height_in = static_cast<uint8_t>(target_height_in);
  base_status.progress_pct = static_cast<uint8_t>(progress_pct);
  base_status.height_in = static_cast<uint8_t>(height_in);
  base_status.allowed = static_cast<uint16_t>(allowed);
  base_status.seq = static_cast<uint8_t>(seq);
  base_status.reason = strbuf[3];
  base_status.brakes = static_cast<rammp::BaseBrakes>(brakes);
  base_status_us = esp_timer_get_time();
}

// SeatMoveStatus (seat_move_status_receive). hmi_strbuf 3: reason (after hmi_base).
WASM_EXPORT(hmi_seat) void hmi_seat(int flags, int kind, int move, int progress_pct, int x_mm,
                                    int y_mm, int swivel_ddeg, int target_x_mm, int target_y_mm,
                                    int target_swivel_ddeg, int seq) {
  seat_status.flags = static_cast<uint8_t>(flags);
  seat_status.kind = static_cast<rammp::SeatMoveKind>(kind);
  seat_status.move = static_cast<rammp::BaseMoveState>(move);
  seat_status.progress_pct = static_cast<uint8_t>(progress_pct);
  seat_status.x_mm = static_cast<int16_t>(x_mm);
  seat_status.y_mm = static_cast<int16_t>(y_mm);
  seat_status.swivel_ddeg = static_cast<int16_t>(swivel_ddeg);
  seat_status.target_x_mm = static_cast<int16_t>(target_x_mm);
  seat_status.target_y_mm = static_cast<int16_t>(target_y_mm);
  seat_status.target_swivel_ddeg = static_cast<int16_t>(target_swivel_ddeg);
  seat_status.seq = static_cast<uint8_t>(seq);
  seat_status.reason = strbuf[3];
  seat_status_us = esp_timer_get_time();
}

WASM_EXPORT(hmi_clock) void hmi_clock(int hour, int minute) {
  char text[8];
  lv_snprintf(text, sizeof(text), "%02d:%02d", hour, minute);
  if (std::strcmp(lv_subject_get_string(&clock_subject), text) != 0) {
    lv_subject_copy_string(&clock_subject, text);
  }
}

// For the page: what the joystick shows now (0 Locked, 1 Active, 2 Driving)
// The panel's checkbox: Skunk Works > Seat while driving.
WASM_EXPORT(hmi_seat_while_driving) void hmi_seat_while_driving(int on) { seat_while_driving = on != 0; }

WASM_EXPORT(hmi_phase) int hmi_phase() {
  if (lv_subject_get_int(&locked_subject) != 0) {
    return 0;
  }
  return mib_state() == rammp::MibSystemState::ENABLED ? 2 : 1;
}
