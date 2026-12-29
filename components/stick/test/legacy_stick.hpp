#pragma once
// What both sides of the stick tests run in: one World for the release's code
// (legacy_stick.cpp), one for hmi::stick, given the same inputs and compared.

#include <array>
#include <cstdint>
#include <optional>
#include <vector>

#include "stick/stick_pipeline.hpp"

namespace stick_test {

inline constexpr hmi::stick::KeyCodes KEYS{.up = 17, .down = 18, .right = 19, .left = 20};
/// A measured stick (the calibration a bench board had).
inline constexpr hmi::stick::CalibrationMv START_CAL{.horizontal = {11.0f, 1507.0f, 2971.0f},
                                                     .vertical = {6.0f, 1510.0f, 2962.0f},
                                                     .twist = {10.0f, 1477.0f, 2960.0f}};

/// What a cycle reads from the rest of the firmware.
struct Inputs {
  int sensitivity = 9;
  bool swap = false;
  bool invert_x = false;
  bool invert_y = false;
  bool calibrating = false;
  bool takes_over = false;
  bool push_assist = false;
  bool start_is_button = false;
  bool drives = false;
  uint8_t seat = 0; // SeatTarget
  uint32_t remote_key = 0;
  bool publishes = true; // whether RTPS takes the sample
  std::optional<hmi::stick::CalibrationMv> new_cal;
};

/// One call out of the cycle. Values are compared as bits, so -0.0 is not 0.0.
struct Event {
  char kind;
  std::array<uint32_t, 3> bits;
  int buttons;
  bool operator==(const Event &) const = default;
};

struct World {
  Inputs in;
  std::vector<Event> events;
  int64_t now_us = 0;
  float smoothed = 0.0f;
  // state the cycle and the button share with the rest
  bool button = false;
  bool wait_centre = false;
  bool refused_push = false;
  uint32_t key = 0;
  uint32_t flick = 0;
  std::array<int32_t, 3> bars{};
  bool select = false;
  int32_t count = 0;
  bool spent = false;

  void note(char kind, float a = 0.0f, float b = 0.0f, float c = 0.0f, int buttons = 0);
  /// A stand-in for the twist's lowpass: it has memory, so a call too many or too few shows.
  float smooth(float mv) {
    smoothed += (mv - smoothed) * 0.34f;
    return smoothed;
  }
  std::optional<hmi::stick::CalibrationMv> take_new_calibration() {
    auto cal = in.new_cal;
    in.new_cal.reset();
    return cal;
  }
};

/// The release's cycle. Its statics live as long as the program, so there is one stick in it.
bool legacy_cycle(World &w, const hmi::stick::RawReadsMv &raw);
/// The release's button edge, the same.
void legacy_edge(World &w, bool active);

} // namespace stick_test
