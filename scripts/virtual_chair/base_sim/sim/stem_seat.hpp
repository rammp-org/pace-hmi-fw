#pragma once
// The virtual chair's seat: stem::StemSeat as base_linkage/main/seat_hooks.hpp uses it (the chair
// build's SeatRunner hooks, included as they are), on simulated drives. Shadows STEM_V3's
// stem_seat.hpp on the rig's include path (sim/ comes first).
//
// The 5-bar: StemController::move_to's checks and its planner, LevelTrajectory (STEM_V3/main, pure
// math: the straight line, or the route around the operable region's edge), at the controller's
// Config defaults: 4 rpm (24 deg/s on the fastest pair, cap 36), 40 deg/s^2, the full-down IK
// reference, the pair limits and OperableRange{}. The drives are taken to follow the plan exactly
// (the board streams the plan to them; their lag and the level guard are not modelled).
// The swivel: SeatSwivel at its defaults: 20 deg/s (cap 30), limits +-90, jogs at 5 deg/s, no
// zero after a power-on (move_to refuses until the zero is set; jogs do not need it). Constant
// speed (the swivel motor's own ramp is not modelled).
//
// KEEP IN STEP with STEM_V3/main stem_controller.hpp (Config, Result, to_string, move_to) and
// seat_swivel.hpp / .cpp (Config, Result, to_string, move_to, jog, set_zero_here).
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <optional>
#include <string>

#include "ik_5bar.hpp"
#include "level_trajectory.hpp"
#include "operable_range.hpp"

namespace stem {

class StemController {
public:
  using Clock = std::chrono::steady_clock;
  enum class Result : uint8_t { Ok, Unreachable, OutOfLimits, ActuatorFailed, InvalidArgument, ZeroMismatch, Measuring, BrakesEngaged };
  static const char *to_string(Result r) {
    switch (r) {
    case Result::Ok: return "ok";
    case Result::Unreachable: return "unreachable";
    case Result::OutOfLimits: return "outside position limits";
    case Result::ActuatorFailed: return "actuator command failed";
    case Result::InvalidArgument: return "invalid argument";
    case Result::ZeroMismatch: return "pair zero mismatch (re-zero required)";
    case Result::Measuring: return "measure mode is on (exit it first)";
    case Result::BrakesEngaged: return "the brakes are engaged (release them first)";
    }
    return "?";
  }
  struct Config { // the parts the sim uses, at the firmware's defaults
    std::array<float, 3> min_deg{-95.0f, -17.0f, -55.0f};
    std::array<float, 3> max_deg{-1.0f, 52.0f, 155.0f};
    OperableRange operable{};
    float default_move_rpm{4.0f};
    float max_rpm{10.0f};
    GeometryConfig geometry{};
    IkReference reference{kFullDownReference};
    float home_x{120.0f};
    float home_y{290.0f};
    float move_accel_deg_s2{40.0f};
    float max_move_speed_deg_s{36.0f};
  };
  struct State {
    bool pose_valid{false};
    float pose_x{0}, pose_y{0}; ///< M3 from the IK reference (as the real State)
  };

  const Config &config() const { return config_; }

  /// The seat standing at HOME (as the chair's seat after "Home the seat").
  bool init() {
    IkSolution s{};
    if (!solve_ik_for_m3_reference(config_.home_x - config_.reference.x, config_.home_y - config_.reference.y,
                                   config_.reference, s, config_.geometry))
      return false;
    pairs_ = {-s.theta1_deg, -s.theta2_deg, -s.m3_angle_deg};
    return true;
  }

  /// As StemController::move_to (rpm 0: the default), from where the seat is.
  Result move_to(float x_rel, float y_rel, float rpm) {
    if (!std::isfinite(x_rel) || !std::isfinite(y_rel)) return Result::InvalidArgument;
    update();
    IkSolution s{};
    if (!solve_ik_for_m3_reference(x_rel, y_rel, config_.reference, s, config_.geometry)) return Result::Unreachable;
    const std::array<float, 3> end{-s.theta1_deg, -s.theta2_deg, -s.m3_angle_deg};
    bool ok = true;
    for (size_t i = 0; i < 3; ++i) ok = ok && end[i] >= config_.min_deg[i] && end[i] <= config_.max_deg[i];
    if (!ok || !config_.operable.contains(end, 0.0f, s.m3[0], s.m3[1])) return Result::OutOfLimits;
    if (!std::isfinite(rpm) || rpm <= 0.0f) rpm = config_.default_move_rpm;
    rpm = std::clamp(rpm, 0.1f, config_.max_rpm);
    LevelTrajectoryLimits limits{};
    limits.speed_deg_s = std::min(rpm * 6.0f, config_.max_move_speed_deg_s);
    limits.accel_deg_s2 = config_.move_accel_deg_s2;
    // a running move re-plans from where its plan is, at the speed it has (as the real one)
    float v0 = 0.0f;
    if (plan_) v0 = plan_->speed_at(t_());
    LevelTrajectory plan;
    switch (plan.plan(pairs_, x_rel, y_rel, 0.0f, config_.reference, config_.geometry, config_.operable,
                      config_.min_deg, config_.max_deg, limits, v0)) {
    case LevelTrajectory::Result::Ok: break;
    case LevelTrajectory::Result::OutOfLimits: return Result::OutOfLimits;
    default: return Result::Unreachable;
    }
    plan_ = std::move(plan);
    t0_ = Clock::now();
    routed_ = plan_->routed();
    duration_ = plan_->duration();
    return Result::Ok;
  }

  /// The drives follow the plan; the move ends when the plan does (+ the drives' settle).
  void update() {
    if (!plan_) return;
    const float t = t_();
    pairs_ = plan_->at(t);
    if (t >= plan_->duration() + kSettleS) {
      pairs_ = plan_->end();
      plan_.reset();
    }
  }
  bool moving() { update(); return plan_.has_value(); }
  /// STOP: the drives stop where the plan is now (their stop ramp is not modelled).
  void stop() { update(); plan_.reset(); }

  State snapshot(bool) {
    update();
    State st;
    IkSolution fk{};
    if (solve_fk_reference(-pairs_[0], -pairs_[1], config_.reference, fk, config_.geometry)) {
      st.pose_valid = true;
      st.pose_x = fk.m3[0] - config_.reference.x;
      st.pose_y = fk.m3[1] - config_.reference.y;
    }
    return st;
  }
  bool last_routed() const { return routed_; }
  float last_duration() const { return duration_; }

private:
  static constexpr float kSettleS = 0.1f;
  float t_() const { return std::chrono::duration<float>(Clock::now() - t0_).count(); }
  Config config_{};
  std::array<float, 3> pairs_{};
  std::optional<LevelTrajectory> plan_;
  Clock::time_point t0_{};
  bool routed_{false};
  float duration_{0};
};

class SeatSwivel {
public:
  using Clock = std::chrono::steady_clock;
  enum class Result : uint8_t { Ok, NoMotor, ProtocolUnconfirmed, NoDirection, NoZero, OutOfLimits, Refused, Fault, CommFailed, InvalidArgument };
  static const char *to_string(Result r) {
    switch (r) {
    case Result::Ok: return "ok";
    case Result::NoMotor: return "swivel motor not answering";
    case Result::ProtocolUnconfirmed: return "swivel protocol (V2 / V3) not confirmed";
    case Result::NoDirection: return "swivel direction test not done";
    case Result::NoZero: return "swivel zero not confirmed since boot";
    case Result::OutOfLimits: return "swivel target outside the limits";
    case Result::Refused: return "swivel refused";
    case Result::Fault: return "swivel guard tripped (clear the fault first)";
    case Result::CommFailed: return "swivel command not sent";
    case Result::InvalidArgument: return "invalid argument";
    }
    return "?";
  }
  static constexpr float kMinDeg = -90.0f, kMaxDeg = 90.0f;
  static constexpr float kDefaultDps = 20.0f, kMaxDps = 30.0f;
  static constexpr float kMaxUnzeroedJogDeg = 10.0f, kMaxJogDeg = 30.0f;
  struct Snapshot {
    bool moving{false};
    bool zero_valid{false};
    float seat_deg{NAN}; ///< from the zero; NaN until it is set
  };

  /// `facing`: where the seat physically faces at power-on (deg, + = left); no zero yet.
  void init(float facing) { phys_ = facing; zeroed_ = false; move_.reset(); hold_.reset(); }

  Result move_to(float seat_deg, float speed_dps) {
    if (!std::isfinite(seat_deg)) return Result::InvalidArgument;
    update();
    if (!zeroed_) return Result::NoZero;
    if (seat_deg < kMinDeg || seat_deg > kMaxDeg) return Result::OutOfLimits;
    start(zero_ + seat_deg, speed(speed_dps));
    return Result::Ok;
  }
  Result jog(float delta_deg, float speed_dps) {
    if (!std::isfinite(delta_deg) || delta_deg == 0.0f) return Result::InvalidArgument;
    update();
    if (std::fabs(delta_deg) > (zeroed_ ? kMaxJogDeg : kMaxUnzeroedJogDeg)) return Result::OutOfLimits;
    const float from = hold_.value_or(phys_); // repeated jogs add up exactly
    const float target = from + delta_deg;
    if (zeroed_ && (target - zero_ < kMinDeg || target - zero_ > kMaxDeg)) return Result::OutOfLimits;
    start(target, speed(std::min(speed_dps > 0.0f ? speed_dps : 5.0f, 10.0f)));
    return Result::Ok;
  }
  Result set_zero_here() {
    update();
    if (move_) return Result::Refused; // zero a still seat
    zero_ = phys_;
    zeroed_ = true;
    return Result::Ok;
  }
  void stop() {
    update();
    if (move_) hold_ = phys_;
    move_.reset();
  }
  void update() {
    if (!move_) return;
    const auto now = Clock::now();
    const float dt = std::chrono::duration<float>(now - last_).count();
    last_ = now;
    const float d = move_->target - phys_, step = move_->dps * std::max(dt, 0.0f);
    if (std::fabs(d) <= step) {
      phys_ = move_->target;
      hold_ = phys_;
      move_.reset();
    } else {
      phys_ += std::copysign(step, d);
    }
  }
  Snapshot snapshot() {
    update();
    return {move_.has_value(), zeroed_, zeroed_ ? phys_ - zero_ : NAN};
  }
  float physical_deg() { update(); return phys_; } ///< where the seat faces (the 3D view)

private:
  struct Move { float target, dps; };
  static float speed(float dps) {
    if (!std::isfinite(dps) || dps <= 0.0f) dps = kDefaultDps;
    return std::clamp(dps, 0.5f, kMaxDps);
  }
  void start(float target, float dps) {
    move_ = Move{target, dps};
    last_ = Clock::now();
    hold_.reset();
  }
  float phys_{0}, zero_{0};
  bool zeroed_{false};
  std::optional<Move> move_;
  std::optional<float> hold_;
  Clock::time_point last_{};
};

class StemSeat {
public:
  StemController &controller() { return controller_; }
  SeatSwivel &swivel() { return swivel_; }
  void stop() { controller_.stop(); swivel_.stop(); } // StemSeat::stop: the 5-bar and the swivel
private:
  StemController controller_;
  SeatSwivel swivel_;
};

} // namespace stem
