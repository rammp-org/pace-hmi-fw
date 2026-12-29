// hmi::stick: the stick pipeline (stick/stick_pipeline.hpp).

#include "stick/stick_pipeline.hpp"

#include <algorithm>
#include <cmath>
#include <utility>

namespace hmi::stick {

namespace {

espp::FloatRangeMapper::Config horizontal_config(const AxisCalMv &a) {
  return {.center = a.center_mv, .minimum = a.min_mv, .maximum = a.max_mv};
}

espp::FloatRangeMapper::Config vertical_config(const AxisCalMv &a) {
  return {.center = a.center_mv, .minimum = a.min_mv, .maximum = a.max_mv, .invert_output = true};
}

espp::FloatRangeMapper::Config twist_config(const AxisCalMv &a) {
  return {.center = a.center_mv,
          .center_deadband = TWIST_CENTER_DEADBAND_MV,
          .minimum = a.min_mv,
          .maximum = a.max_mv,
          .range_deadband = TWIST_RANGE_DEADBAND_MV};
}

espp::Joystick::Config joystick_config(const CalibrationMv &cal) {
  espp::Joystick::Config config;
  config.x_calibration = horizontal_config(cal.horizontal);
  config.y_calibration = vertical_config(cal.vertical);
  config.z_calibration = twist_config(cal.twist);
  config.type = espp::Joystick::Type::CIRCULAR;
  config.center_deadzone_radius = CENTER_DEADZONE_RADIUS;
  config.range_deadzone = RANGE_DEADZONE;
  config.log_level = espp::Logger::Verbosity::WARN;
  return config;
}

} // namespace

Position mount(Position p, bool swap, bool invert_x, bool invert_y) {
  if (swap) {
    std::swap(p.x, p.y);
  }
  if (invert_x) {
    p.x = -p.x;
  }
  if (invert_y) {
    p.y = -p.y;
  }
  return p;
}

// Analog -> keypad level. Schmitt trigger (engage past `engage`, release
// below `release`) so the boundary can't chatter; between the two
// thresholds the previous state holds. The direction is recomputed every
// cycle, so rolling the stick from one direction to another re-aims
// without needing to pass through center. The larger component wins, so a
// diagonal resolves to one direction rather than two.
//
// How far the stick must go to count as a key is the UI Settings stick
// sensitivity, 1..10. The position is rescaled past the circular dead
// zone -- 0 at its edge, 1 at the gate -- so the thresholds are fractions
// of the travel OUTSIDE it: level 1 engages at 0.30 (about 36% of the
// full throw), level 10 at 0.01, the moment the stick leaves the dead
// zone, and the default 9 at ~0.04 (about 14%; it was 0.06, and 0.20
// before that). Release is half the engage, so the key lets go on the
// way back rather than chattering at the boundary. The dead zone itself
// (CENTER_DEADZONE_RADIUS, shared with driving) is what keeps rest
// noise from engaging at any level.
KeyThresholds key_thresholds(int sensitivity) {
  const int level = std::clamp(sensitivity, SENSITIVITY_MIN, SENSITIVITY_MAX);
  const float engage = 0.30f - (static_cast<float>(level - 1) * (0.29f / 9.0f));
  return {.engage = engage, .release = engage * 0.5f};
}

bool key_engaged(bool engaged, bool calibrating, const Position &p,
                 const KeyThresholds &thresholds) {
  const float mag = std::max(std::abs(p.x), std::abs(p.y));
  if (calibrating) {
    return false; // "hold LEFT" must not page the menus or exit
  }
  if (mag > thresholds.engage) {
    return true;
  }
  return mag < thresholds.release ? false : engaged;
}

uint32_t key_direction(const Position &p, const KeyCodes &codes) {
  if (std::abs(p.x) >= std::abs(p.y)) {
    return p.x > 0 ? codes.right : codes.left;
  }
  // +Y is up after the vertical axis's inversion, and up the list is prev
  return p.y > 0 ? codes.up : codes.down;
}

StickPipeline::StickPipeline(const CalibrationMv &cal, const KeyCodes &keys)
    : keys_(keys)
    , joystick_(joystick_config(cal)) {}

void StickPipeline::apply_calibration(const CalibrationMv &cal) {
  joystick_.set_calibration(horizontal_config(cal.horizontal), vertical_config(cal.vertical),
                            CENTER_DEADZONE_RADIUS, RANGE_DEADZONE);
  joystick_.set_z_calibration(twist_config(cal.twist));
}

Position StickPipeline::map(float horizontal_mv, float vertical_mv, float twist_mv) {
  joystick_.update(horizontal_mv, vertical_mv, twist_mv);
  return {.x = joystick_.x(), .y = joystick_.y(), .twist = joystick_.z()};
}

} // namespace hmi::stick
