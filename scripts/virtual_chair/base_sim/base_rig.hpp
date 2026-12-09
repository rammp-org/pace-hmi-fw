#pragma once
// The virtual chair's base: the base firmware's OWN pose code (BaseController + PoseRunner from
// prototype-fw/base_linkage/main, the files the board builds) on 8 simulated Eyou actuators
// (sim/eyou_motor.hpp: trapezoid moves in real time) at the firmware's own settings; and its seat
// moves (since 2026-12-08): the base's own SeatRunner + seat_hooks.hpp (the joystick's seat page)
// on a simulated seat (sim/stem_seat.hpp: the seat firmware's own route planner, LevelTrajectory,
// at its speeds; the swivel unzeroed after power-on, as the chair).
// Shared by base_sim.cpp (base_sim.exe: the script's helper, stdin / stdout) and base_sim_web.cpp
// (base_sim.wasm: the same inside virtual_joystick.html).
//
// Commands (one line each, the same for both):
//   pose <holo|fwd|h3..h9|none> <press 0..255>   a BasePoseCommand (resent while it runs)
//   stop <why>                                   PoseRunner::stop (stick, DISABLE, brakes, ...)
//   block <why>                                  why a move may not start ("block" alone: free)
//   seat <kind> <seq> <x_mm> <y_mm> <swivel_ddeg> a SeatMoveCommand (base_message.hpp Rev D kinds)
//   seatstop <why>                               SeatRunner::stop (DISABLE, brakes engaged, ...)
//   seatblock <why>                              why a seat move may not start ("seatblock": free)
// Status (status_json): {"ready","at","move","target","pct","height","allowed","reason","active",
//   "moving","pose":{"corner":{"FL":s,...},"mid":{"L":[d1,d2],"R":[d1,d2]}}} -- the pose in the
//   3D page's terms (corner s; middle cranks as the change from the CAD pose),
//   "seat":{SeatMoveStatus: "flags","kind","move","pct","x","y","sw","tx","ty","tsw","reason";
//   live, for the 3D: "lx","ly" (mm from the CAD home), "lsw" (where it faces, deg), "zeroed"}.
#include <array>
#include <atomic>
#include <cmath>
#include <functional>
#include <memory>
#include <optional>
#include <sstream>
#include <string>

#include "base_controller.hpp"
#include "pose_runner.hpp"
#include "seat_hooks.hpp" // includes sim/stem_seat.hpp (the simulated seat) and seat_runner.hpp

namespace base_rig {

using namespace base;
using T = PoseRunner::Target;

inline std::string json_str(const std::string &s) {
  std::string o = "\"";
  for (char c : s) {
    if (c == '"' || c == '\\') o += '\\';
    if (static_cast<unsigned char>(c) < 0x20) continue;
    o += c;
  }
  return o + "\"";
}

inline std::string target_name(const std::optional<T> &t) {
  if (!t) return "null";
  if (t->kind == T::Kind::Holo) return "\"holo\"";
  if (t->kind == T::Kind::Fwd) return "\"fwd\"";
  return "\"h" + std::to_string(t->inches) + "\"";
}

inline std::optional<T> parse_target(const std::string &w) {
  if (w == "holo") return T{T::Kind::Holo, 0};
  if (w == "fwd") return T{T::Kind::Fwd, 0};
  if (w.size() == 2 && w[0] == 'h' && w[1] >= '3' && w[1] <= '9')
    return T{T::Kind::Height, static_cast<uint8_t>(w[1] - '0')};
  return std::nullopt;
}

struct Rig {
  CanBus bus;
  std::array<EyouMotor, kMotorCount> m{{EyouMotor(bus, 108), EyouMotor(bus, 107), EyouMotor(bus, 110),
                                       EyouMotor(bus, 112), EyouMotor(bus, 109), EyouMotor(bus, 111),
                                       EyouMotor(bus, 114), EyouMotor(bus, 113)}};
  std::unique_ptr<BaseController> c;
  std::unique_ptr<PoseRunner> runner;
  std::string blocked;
  stem::StemSeat seat;
  std::unique_ptr<SeatRunner> seat_runner;
  std::string seat_blocked;
  int ticks{0};
  std::atomic<bool> planned{false};
  std::function<void(const std::string &)> log;

  /// Builds the rig standing at HOME (3 in), drives on. False if HOME is not reachable.
  bool init(std::function<void(const std::string &)> log_fn) {
    log = std::move(log_fn);
    const double zero[] = {0, 0, 9.169, -255.691, 103.841, 131.056, 0, 0}; // middles: Ken's zeros (deg)
    const auto home = poses::level_pose(poses::kHomeHeightIn * poses::kInch);
    if (!home) {
      log("HOME pose not reachable in this geometry");
      return false;
    }
    // raw readings from the HOME pose through the calibration (base_calibration.hpp)
    const double s_of[kMotorCount] = {home->s[0], home->s[1], 0, 0, 0, 0, home->s[2], home->s[3]};
    for (size_t i = 0; i < kMotorCount; ++i) {
      const auto &mm = kMotors[i];
      double raw = 0;
      if (mm.role == Role::Corner) {
        raw = mm.raw_ref_deg + (s_of[i] - kCornerSRef); // corner_sign +1
      } else {
        const int side = mm.side == Side::Left ? 0 : 1;
        const double a = home->a[side][mm.role == Role::MidFront ? 0 : 1];
        raw = zero[i] + (a + 90.0) * mid_side_sign(mm.side);
        m[i].nvs_zero = static_cast<int32_t>(
            std::lround(zero[i] * EyouMotor::kPulsesPerOutputTurn / EyouMotor::kDegreesPerOutputTurn));
      }
      m[i].set_raw(raw);
    }
    // The firmware's settings (base_linkage/main/main.cpp): profile 20 deg/s, 40 deg/s^2 (2x since
    // 2026-12-04), ceiling 120; heights 40 mm/s. KEEP IN STEP with main.cpp.
    c = std::make_unique<BaseController>(BaseController::Config{
        .motors = m, .can_ok = true, .can_bus = &bus, .corner_sign = {1, 1, 0, 0, 0, 0, 1, 1},
        .boot_torque_permille = 187, .max_torque_permille = 300,
        .profile = {20.0f, 40.0f, 40.0f}, .max_speed_deg_s = 120.0f});
    c->initialize();
    c->release_brakes(); // the joystick's brakes are the caller's: here the drives just hold
    runner = std::make_unique<PoseRunner>(PoseRunner::Config{
        .pose = [this] {
          const auto d = c->drive_pose();
          return PoseRunner::LivePose{d.sides, d.moving};
        },
        .blocked = [this]() -> std::string { return blocked; },
        .move_group = [this](const PoseRunner::Group &g) {
          std::string why;
          const auto r = c->move_group({.corner_s = g.corner_s, .corner_scale = g.corner_scale, .mid = g.mid,
                                        .mid_scale = g.mid_scale}, why);
          return r == BaseController::Result::Ok ? std::string() : (why.empty() ? BaseController::to_string(r) : why);
        },
        .move_level = [this](float y, float mm_s) {
          std::string why;
          const auto r = c->move_level(y, mm_s, 0.0f, 0.0f, why);
          return r == BaseController::Result::Ok ? std::string() : (why.empty() ? BaseController::to_string(r) : why);
        },
        .stop = [this](const char *why) {
          log(std::string(why) + ": STOP");
          c->stop();
        },
        .speed_deg_s = [this] { return c->speed(); },
        .log = [this](const std::string &s) { log(s); },
        .level_speed_mm_s = 40.0f, // main.cpp's: heights at 40 mm/s
    });
    // the seat at its HOME, the swivel facing forward with no zero (as after a power-on)
    if (!seat.controller().init()) {
      log("seat HOME not reachable");
      return false;
    }
    seat.swivel().init(0.0f);
    seat_runner = std::make_unique<SeatRunner>(stem_seat_hooks(seat, [this] { seat.stop(); }));
    seat_runner->set_blocked([this] { return seat_blocked; });
    return true;
  }

  /// The stored routes, as the board does after boot (~0.1 s on a PC). Before this, tick() waits.
  void precompute() {
    runner->precompute();
    planned = true;
    log("stored routes ready");
  }

  /// One command line (see the top of this file).
  void command(const std::string &line) {
    std::istringstream ss(line);
    std::string cmd;
    ss >> cmd;
    std::string rest;
    std::getline(ss, rest);
    const auto p = rest.find_first_not_of(' ');
    rest = p == std::string::npos ? std::string() : rest.substr(p);
    if (cmd == "pose") {
      std::istringstream a(rest);
      std::string w;
      int press = 0;
      a >> w >> press;
      runner->request(parse_target(w), static_cast<uint8_t>(press & 0xFF));
    } else if (cmd == "stop") {
      runner->stop(rest.empty() ? "stop" : rest);
    } else if (cmd == "block") {
      blocked = rest;
    } else if (cmd == "seat") {
      std::istringstream a(rest);
      int kind = 0, seq = 0, x = 0, y = 0, sw = 0;
      a >> kind >> seq >> x >> y >> sw;
      const rammp::SeatMoveCommand m{static_cast<rammp::SeatMoveKind>(kind), static_cast<uint8_t>(seq & 0xFF),
                                     static_cast<int16_t>(x), static_cast<int16_t>(y), static_cast<int16_t>(sw)};
      const auto line = seat_runner->command(m);
      if (!line.empty()) {
        log(line);
        if (m.kind == rammp::SeatMoveKind::POINT && seat_runner->moving()) {
          char d[96];
          std::snprintf(d, sizeof(d), "  seat plan: %.1f s%s", seat.controller().last_duration(),
                        seat.controller().last_routed() ? ", routed around the region's edge" : ", straight");
          log(d);
        }
      }
    } else if (cmd == "seatstop") {
      if (seat_runner->stop(rest.empty() ? "stop" : rest)) log("seat move stopped: " + rest);
    } else if (cmd == "seatblock") {
      seat_blocked = rest;
    }
  }

  /// 20 Hz, as the board's pose and watchdog tasks.
  void tick() {
    if (planned) runner->tick();
    c->watchdog_tick();
    if (++ticks % 2 == 0) { // 10 Hz, as the link's seat_moves timer
      const auto line = seat_runner->tick();
      if (!line.empty()) log(line);
    }
  }

  std::string status_json() {
    const auto live = runner->live();
    const auto st = runner->status(live);
    std::ostringstream o;
    o.setf(std::ios::fixed);
    o.precision(3);
    o << "{\"ready\":" << (planned ? "true" : "false") << ",\"at\":" << target_name(st.at)
      << ",\"move\":" << static_cast<int>(st.move) << ",\"target\":" << target_name(st.target)
      << ",\"pct\":" << static_cast<int>(st.progress_pct) << ",\"height\":" << static_cast<int>(st.height_in)
      << ",\"allowed\":" << st.allowed << ",\"reason\":" << json_str(st.reason)
      << ",\"active\":" << (st.active ? "true" : "false") << ",\"moving\":" << (live.moving ? "true" : "false");
    if (live.sides[0] && live.sides[1]) {
      const SidePose &l = *live.sides[0], &r = *live.sides[1];
      o << ",\"pose\":{\"corner\":{\"FL\":" << l.front_s << ",\"FR\":" << r.front_s << ",\"RL\":" << l.rear_s
        << ",\"RR\":" << r.rear_s << "},\"mid\":{\"L\":[" << l.a1 - mid::kA1Cad << "," << l.a2 - mid::kA2Cad
        << "],\"R\":[" << r.a1 - mid::kA1Cad << "," << r.a2 - mid::kA2Cad << "]}}";
    } else {
      o << ",\"pose\":null";
    }
    const auto ss = seat_runner->status();
    o << ",\"seat\":{\"flags\":" << static_cast<int>(ss.flags) << ",\"kind\":" << static_cast<int>(ss.kind)
      << ",\"move\":" << static_cast<int>(ss.move) << ",\"pct\":" << static_cast<int>(ss.progress_pct)
      << ",\"x\":" << ss.x_mm << ",\"y\":" << ss.y_mm << ",\"sw\":" << ss.swivel_ddeg << ",\"tx\":" << ss.target_x_mm
      << ",\"ty\":" << ss.target_y_mm << ",\"tsw\":" << ss.target_swivel_ddeg << ",\"reason\":" << json_str(ss.reason);
    auto &sc = seat.controller();
    const auto sp = sc.snapshot(false);
    const auto &ref = sc.config().reference;
    o.precision(2);
    if (sp.pose_valid) // the wire frame, as seat_hooks.hpp's pose hook
      o << ",\"lx\":" << sp.pose_x + ref.x - 66.0f << ",\"ly\":" << sp.pose_y + ref.y - 208.5f;
    o << ",\"lsw\":" << seat.swivel().physical_deg() << ",\"zeroed\":" << (seat.swivel().snapshot().zero_valid ? "true" : "false")
      << "}}";
    return o.str();
  }
};

} // namespace base_rig
