#pragma once
// hmi::stick: the stick pipeline. Raw millivolts from the three pots in; the keypad key, the
// drive command and the seat command out. Everything it reads or writes outside itself goes
// through the `Io` the caller passes to cycle(), in a fixed order, so the tests run it as the
// stick task does (CS-SAF-02).
//
// Moved from v6.1.0-alpha's stick task (main.cpp, adc_task_fn) without a change of behaviour:
// components/stick/test runs that code, copied verbatim, beside this one.
//
// No LVGL, no ESP-IDF, no RTPS, no allocation after construction. The mapping itself is
// components/joystick (espp::Joystick).

#include <cstdint>
#include <optional>

#include "joystick.hpp"

namespace hmi::stick {

/// UI Settings' stick sensitivity (main static_asserts that settings_spec.h still says so).
inline constexpr int SENSITIVITY_MIN = 1;
inline constexpr int SENSITIVITY_MAX = 10;

/// X/Y are one circular gimbal, so their per-axis deadbands are 0 and the
/// deadzone lives on the vector radius instead. The APEM HF44S10 has a square
/// gate, but the output stays CIRCULAR: a corner reads ~(0.71, 0.71) rather
/// than (1, 1), so the MCB never sees a speed above 1.
inline constexpr float CENTER_DEADZONE_RADIUS = 0.10f;
inline constexpr float RANGE_DEADZONE = 0.05f;
/// Twist is a separate pot on its own axis, so it carries its own deadbands.
inline constexpr float TWIST_CENTER_DEADBAND_MV = 60.0f;
inline constexpr float TWIST_RANGE_DEADBAND_MV = 40.0f;

/// How many centred sticks follow the last live one on a seat topic: ~1/3 s at 30 Hz.
inline constexpr int SEAT_STOP_SAMPLES = 10;

/// One pot's travel in raw ADC millivolts: min < center < max (joystick_cal's job).
struct AxisCalMv {
  float min_mv;
  float center_mv;
  float max_mv;
};

/// The three pots. AXIS WIRING: the gimbal pots are cross-wired relative to the channel names.
/// ADC1_CH1 (GPIO17) is the HORIZONTAL axis and reads higher to the right, so
/// it feeds the joystick's X with no inversion. ADC1_CH0 (GPIO16) is the
/// VERTICAL axis and reads *lower* moving up, so it feeds Y with invert_output
/// — after which +Y is up, as the rest of the code assumes. Twist reads higher
/// clockwise. Fixed here so every consumer (UI bars, the keypad, RTPS)
/// sees correct axes without compensating itself; joystick_cal's step
/// prompts rely on the same directions.
struct CalibrationMv {
  AxisCalMv horizontal;
  AxisCalMv vertical;
  AxisCalMv twist;
};

/// The stick, calibrated: each axis in [-1, 1], exactly 0 inside its dead zone, +x right,
/// +y forward/up, +twist clockwise.
struct Position {
  float x;
  float y;
  float twist;
};

/// One cycle's reads, raw millivolts; empty when that read failed. Named, because X and Y
/// swapped would map the stick onto the wrong axes and no compiler can see it.
struct RawReadsMv {
  std::optional<float> horizontal_mv; ///< ADC1_CH1 (GPIO17)
  std::optional<float> vertical_mv;   ///< ADC1_CH0 (GPIO16)
  std::optional<float> twist_mv;      ///< ADC2_CH3 (GPIO52), averaged
};

/// Fractions of the travel outside the dead zone where a key engages and lets go.
struct KeyThresholds {
  float engage;
  float release;
};

/// The key codes the keypad takes (LVGL's LV_KEY_*, passed in so this stays LVGL-free).
struct KeyCodes {
  uint32_t up;
  uint32_t down;
  uint32_t right;
  uint32_t left;
};

/// Which topic the stick moves the seat on. The values are rtps_comms' SeatStick
/// (main static_asserts it).
enum class SeatTarget : uint8_t { NONE, SEAT, SWIVEL };

/// The stick as mounted: UI Settings can swap its axes and mirror either one. Swap first, then
/// mirror, so "mirror left/right" always means the direction the user pushes, whatever the swap
/// did. Twist is untouched.
[[nodiscard]] Position mount(Position p, bool swap, bool invert_x, bool invert_y);

/// The key's thresholds at a sensitivity (clamped to its range).
[[nodiscard]] KeyThresholds key_thresholds(int sensitivity);

/// The key's Schmitt trigger: let go while calibrating, engaged past `engage`, let go below
/// `release`, and `engaged` unchanged between the two. The larger axis counts.
[[nodiscard]] bool key_engaged(bool engaged, bool calibrating, const Position &p,
                               const KeyThresholds &thresholds);

/// The direction of the larger axis, as a key; a tie goes to x.
[[nodiscard]] uint32_t key_direction(const Position &p, const KeyCodes &codes);

/// One instance, owned by the stick task. `Io` is what one cycle talks to, in this order:
///
///   std::optional<CalibrationMv> take_new_calibration();
///   float smooth_twist_mv(float twist_mv);
///   void note_raw_mv(float horizontal_mv, float vertical_mv, float twist_mv);
///   bool calibrating();                    // a calibration run owns the stick
///   bool swap(); bool invert_x(); bool invert_y(); int sensitivity();     // UI Settings
///   bool ends_mode();                      // a push now ends the MIB's mode
///   bool push_assist(); bool start_is_button(); void refuse_push();       // see update_key
///   uint32_t key(); uint32_t remote_key(); void set_key(uint32_t); void set_flick(uint32_t);
///   void show(const Position &p);          // the bars
///   void centred();                        // the stick is back in its dead zone
///   bool button_pressed(); void exit_push_assist();
///   bool takes_over(); bool drives(); bool wait_centre();                 // see drive
///   bool publish(const Position &p, bool button_pressed);
///   SeatTarget seat_target();
///   void publish_seat(SeatTarget target, const Position &p, bool button_pressed);
class StickPipeline {
public:
  /// @param cal what the stick starts on
  /// @param keys the keypad's codes
  StickPipeline(const CalibrationMv &cal, const KeyCodes &keys);

  /// Raw millivolts to the calibrated position: a circular dead zone on X/Y, twist on its own.
  /// Beyond the calibrated travel reads as full.
  [[nodiscard]] Position map(float horizontal_mv, float vertical_mv, float twist_mv);

  /// @brief One cycle of the stick task.
  /// @return whether the drive command was published. A cycle with a failed read calls nothing
  ///         on `io` and publishes nothing: the MIB stops the chair on a silent stick.
  /// Always inlined, with the functions it calls: they are used once, and the stick task's
  /// frame stays what it was.
  template <typename Io>
  [[nodiscard, gnu::always_inline]] inline bool cycle(Io &io, const RawReadsMv &raw);

private:
  void apply_calibration(const CalibrationMv &cal);
  template <typename Io>
  [[gnu::always_inline]] inline void update_key(Io &io, const Position &p, bool calibrating);
  template <typename Io>
  [[gnu::always_inline]] inline bool drive(Io &io, const Position &p, bool calibrating);
  template <typename Io>
  [[gnu::always_inline]] inline void move_seat(Io &io, const Position &p, bool calibrating);

  KeyCodes keys_;
  espp::Joystick joystick_;
  bool engaged_ = false;                 // the key's trigger
  bool spent_ = false;                   // this push began in a mode it ends
  SeatTarget moving_ = SeatTarget::NONE; // the seat topic last sent a live stick
  int stop_left_ = 0;                    // centred sticks still owed to it
};

template <typename Io> inline bool StickPipeline::cycle(Io &io, const RawReadsMv &raw) {
  if (!raw.vertical_mv || !raw.horizontal_mv || !raw.twist_mv) {
    return false;
  }
  // A calibration run just finished: switch to it here, between two
  // samples, on the task that owns the stick.
  if (const auto cal = io.take_new_calibration()) {
    apply_calibration(*cal);
  }
  const float twist_smoothed = io.smooth_twist_mv(*raw.twist_mv);
  io.note_raw_mv(*raw.horizontal_mv, *raw.vertical_mv, twist_smoothed);
  // While a calibration run owns the stick nothing downstream may act on
  // it: the user is being told to push it to every end in turn.
  const bool calibrating = io.calibrating();
  const Position mapped = map(*raw.horizontal_mv, *raw.vertical_mv, twist_smoothed);
  // Mounted here, once, so the bars, the UI keys and the MCB all get the same stick.
  const bool swap = io.swap();
  const bool invert_x = io.invert_x();
  const bool invert_y = io.invert_y();
  const Position p = mount(mapped, swap, invert_x, invert_y);
  update_key(io, p, calibrating);
  io.show(p);
  const bool published = drive(io, p, calibrating);
  move_seat(io, p, calibrating);
  return published;
}

template <typename Io>
inline void StickPipeline::update_key(Io &io, const Position &p, bool calibrating) {
  const KeyThresholds thresholds = key_thresholds(io.sensitivity());
  const bool was_engaged = engaged_;
  engaged_ = key_engaged(engaged_, calibrating, p, thresholds);
  // Like the button: a push that began in a mode it ends is
  // spent on ending it and moves no focus until the stick is let go.
  if (!engaged_) {
    spent_ = false;
  } else if (!was_engaged && io.ends_mode()) {
    spent_ = true;
    if (io.push_assist() && io.start_is_button()) {
      io.refuse_push(); // the button ends it, not the stick
    }
  }
  const uint32_t was = io.key();
  if (io.remote_key() != 0) {
    io.set_key(io.remote_key());
  } else {
    io.set_key(engaged_ && !spent_ ? key_direction(p, keys_) : 0);
  }
  // A fresh engage (or a re-aim) is latched for the keypad.
  if (const uint32_t now = io.key(); now != 0 && now != was) {
    io.set_flick(now);
  }
}

// Sends the MCB the same calibrated -1..+1 values the bars show (+Y
// forward, deadzones applied), so it needs no calibration of its own.
// Centred whenever the stick is doing something else: while a
// calibration run sweeps it, and whenever it is walking the UI rather
// than driving -- any screen but Drive, or Drive with the menu open
// (drives). Drive stays ACTIVE across the menu and the other
// screens, as the spec draws it, so this is what keeps a push meant for
// the next row from moving the chair. In AUTONOMOUS the stick goes out whatever the screen,
// even mid-calibration: there it only ever stops the chair (takes_over).
// And centred after a request to drive until the stick has come back to its
// dead zone (exactly 0 there), so a push still held from the Locked screen
// never becomes a drive (wait_centre).
template <typename Io>
inline bool StickPipeline::drive(Io &io, const Position &p, bool calibrating) {
  if (p.x == 0.0f && p.y == 0.0f) {
    io.centred();
  }
  // PUSH_ASSIST ends on the input "Start driving" names: any stick movement out of
  // its dead zones (every axis reads exactly 0 inside them), or the button. The MIB
  // does not read the stick in push assist, so the HMI asks it to leave.
  if (io.push_assist()) {
    const bool moved = p.x != 0.0f || p.y != 0.0f || p.twist != 0.0f;
    if (io.start_is_button() ? io.button_pressed() : moved) {
      io.exit_push_assist();
    }
  }
  const bool neutral = !io.takes_over() && (calibrating || !io.drives() || io.wait_centre());
  return io.publish(neutral ? Position{0.0f, 0.0f, 0.0f} : p, io.button_pressed());
}

// On SeatControlScreen the stick goes to the seat or the swivel instead, on
// that one's own topic, as it is. Only while it is up (seat_target), then a
// centred stick SEAT_STOP_SAMPLES times, so the seat is told to stop
// rather than left to time out on a stream that just ended.
template <typename Io>
inline void StickPipeline::move_seat(Io &io, const Position &p, bool calibrating) {
  constexpr Position CENTRED{0.0f, 0.0f, 0.0f};
  const bool pressed = io.button_pressed();
  const SeatTarget target = calibrating ? SeatTarget::NONE : io.seat_target();
  if (target != SeatTarget::NONE) {
    if (moving_ != SeatTarget::NONE && moving_ != target) {
      io.publish_seat(moving_, CENTRED, false);
    }
    io.publish_seat(target, p, pressed);
    moving_ = target;
    stop_left_ = SEAT_STOP_SAMPLES;
  } else if (stop_left_ > 0) {
    io.publish_seat(moving_, CENTRED, false);
    stop_left_--;
  }
}

} // namespace hmi::stick
