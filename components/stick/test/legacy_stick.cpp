// The stick task's cycle and the stick button's edge as main.cpp had them in v6.1.0-alpha: the
// test's oracle. Between the "verbatim" marks the text is the release's; the rest is stand-ins
// for LVGL, RTPS, the calibration run and the settings.
#include "legacy_stick.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <mutex>
#include <optional>
#include <utility>

#include "joystick.hpp"

namespace {

stick_test::World *world = nullptr;

// Stand-ins: the same names, reading and writing the test's world.
struct JoystickAxisCal {
  float min_mv;
  float center_mv;
  float max_mv;
};
using JoystickCal = std::array<JoystickAxisCal, 3>;
enum : size_t { JOY_HORIZONTAL, JOY_VERTICAL, JOY_TWIST };
constexpr int SETTINGS_STICK_SENSITIVITY_MIN = 1;
constexpr int SETTINGS_STICK_SENSITIVITY_MAX = 10;
constexpr uint32_t LV_KEY_UP = stick_test::KEYS.up;
constexpr uint32_t LV_KEY_DOWN = stick_test::KEYS.down;
constexpr uint32_t LV_KEY_RIGHT = stick_test::KEYS.right;
constexpr uint32_t LV_KEY_LEFT = stick_test::KEYS.left;
enum class SeatStick : uint8_t { NONE, SEAT, SWIVEL };
namespace rammp {
enum class Buttons : uint8_t { NONE, JOYSTICK };
}

std::atomic<int> stick_sensitivity{9};
std::atomic<bool> stick_invert_x{false};
std::atomic<bool> stick_invert_y{false};
std::atomic<bool> stick_swap{false};
std::atomic<bool> stick_drives{false};
std::atomic<bool> stick_wait_centre{false};
std::atomic<bool> stick_takes_over{false};
std::atomic<bool> push_assist{false};
std::atomic<bool> drive_start_button{false};
std::atomic<bool> push_assist_refused_input{false};
std::atomic<SeatStick> stick_seat{SeatStick::NONE};
std::atomic<uint32_t> joy_key{0};
std::atomic<uint32_t> remote_key{0};
std::atomic<uint32_t> joy_flick{0};
std::atomic<bool> joy_button_pressed{false};
std::atomic<bool> select_key{false};
bool button_takes_over = false;
std::recursive_mutex lvgl_mutex;
int adc_x_subject = 0;
int adc_y_subject = 0;
int adc_twist_subject = 0;
int button_pressed_subject = 0;
int button_count_subject = 0;

void lv_subject_set_int(int *subject, int32_t value) { *subject = value; }
int32_t lv_subject_get_int(const int *subject) { return *subject; }
int64_t esp_timer_get_time() { return world->now_us; }
float twist_lowpass(float mv) { return world->smooth(mv); }
std::optional<JoystickCal> joystick_cal_take_new() {
  const auto cal = world->take_new_calibration();
  if (!cal) {
    return std::nullopt;
  }
  const auto axis = [](const hmi::stick::AxisCalMv &a) {
    return JoystickAxisCal{a.min_mv, a.center_mv, a.max_mv};
  };
  return JoystickCal{axis(cal->horizontal), axis(cal->vertical), axis(cal->twist)};
}
void joystick_cal_note_raw(float h, float v, float t) { world->note('r', h, v, t); }
bool joystick_cal_running() { return world->in.calibrating; }
void push_assist_exit() { world->note('e'); }
bool rtps_comms_publish_adc(float x, float y, float twist, rammp::Buttons buttons) {
  // Where the cycle has just shown the bars, unless the UI was busy: nothing between the two
  // can be seen from outside.
  world->note('p', x, y, twist, static_cast<int>(buttons));
  return world->in.publishes;
}
bool rtps_comms_publish_seat_stick(SeatStick target, float x, float y, float twist,
                                   rammp::Buttons buttons) {
  world->note(target == SeatStick::SEAT ? 's' : 'w', x, y, twist, static_cast<int>(buttons));
  return true;
}

// ---------------------------------------------------------------------------- verbatim
// clang-format off
static bool stick_ends_mode() { return stick_takes_over.load() || push_assist.load(); }
static bool button_ends_mode() { return stick_takes_over.load() || push_assist.load(); }

static constexpr float kStickCenterDeadzoneRadius = 0.10f;
static constexpr float kStickRangeDeadzone = 0.05f;
// Twist is a separate pot on its own axis, so it carries its own deadbands.
static constexpr float kTwistCenterDeadbandMv = 60.0f;
static constexpr float kTwistRangeDeadbandMv = 40.0f;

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
// clang-format on
// ---------------------------------------------------------------------------- verbatim ends

void load(const stick_test::Inputs &in) {
  stick_sensitivity = in.sensitivity;
  stick_invert_x = in.invert_x;
  stick_invert_y = in.invert_y;
  stick_swap = in.swap;
  stick_drives = in.drives;
  stick_takes_over = in.takes_over;
  push_assist = in.push_assist;
  drive_start_button = in.start_is_button;
  stick_seat = static_cast<SeatStick>(in.seat);
  remote_key = in.remote_key;
}

} // namespace

bool stick_test::legacy_cycle(World &w, const hmi::stick::RawReadsMv &raw) {
  world = &w;
  load(w.in);
  joy_button_pressed = w.button;
  stick_wait_centre = w.wait_centre;
  joy_key = w.key;
  joy_flick = w.flick;
  push_assist_refused_input = false;
  const auto &horiz_mv = raw.horizontal_mv;
  const auto &vert_mv = raw.vertical_mv;
  const auto &twist_mv = raw.twist_mv;
  static const JoystickCal joystick_cal{{{START_CAL.horizontal.min_mv, START_CAL.horizontal.center_mv,
                                          START_CAL.horizontal.max_mv},
                                         {START_CAL.vertical.min_mv, START_CAL.vertical.center_mv,
                                          START_CAL.vertical.max_mv},
                                         {START_CAL.twist.min_mv, START_CAL.twist.center_mv,
                                          START_CAL.twist.max_mv}}};
  // -------------------------------------------------------------------------- verbatim
  // clang-format off
  static espp::Joystick stick({.x_calibration = stick_horizontal_config(joystick_cal),
                               .y_calibration = stick_vertical_config(joystick_cal),
                               .z_calibration = stick_twist_config(joystick_cal),
                               .type = espp::Joystick::Type::CIRCULAR,
                               .center_deadzone_radius = kStickCenterDeadzoneRadius,
                               .range_deadzone = kStickRangeDeadzone,
                               .log_level = espp::Logger::Verbosity::WARN});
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
  // clang-format on
  // -------------------------------------------------------------------------- verbatim ends
  w.bars = {adc_x_subject, adc_y_subject, adc_twist_subject};
  w.wait_centre = stick_wait_centre;
  w.key = joy_key;
  w.flick = joy_flick;
  w.refused_push = push_assist_refused_input;
  return adc_published;
}

void stick_test::legacy_edge(World &w, bool active) {
  world = &w;
  load(w.in);
  select_key = false;
  push_assist_refused_input = false;
  stick_button_edge(active);
  w.button = joy_button_pressed;
  w.select = select_key;
  w.count = button_count_subject;
  w.spent = button_takes_over;
  w.refused_push = push_assist_refused_input;
}
