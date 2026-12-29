#pragma once
// Shared helpers for the RTPS spec app (tests/host/rtps_spec): the wire codec exactly as the
// firmware calls it (espp's Publisher/Subscriber: cdr::serialize_into<xcdr1> and
// cdr::deserialize<T>, managed_components/espp__rtps/include/rtps_pubsub.hpp:88-102, 182),
// and field-by-field equality with floats compared bit for bit (NaN == NaN, -0 != +0).

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <span>
#include <string>
#include <vector>

#include <cdr/cdr.hpp>

#include "hmi_rtps_spec.hpp"
#include "messages/motor_message.hpp"

namespace rtps_test {

using Bytes = std::vector<uint8_t>;

/// The float with these IEEE-754 bits.
inline float F(uint32_t bits) { return std::bit_cast<float>(bits); }
inline uint32_t bits(float value) { return std::bit_cast<uint32_t>(value); }

/// What espp's Publisher puts on the wire: header + XCDR1, little-endian.
template <class T> Bytes encode(const T &value) {
  Bytes out(cdr::serialized_size<cdr::xcdr1>(value));
  const auto written =
      cdr::serialize_into<cdr::xcdr1>(value, std::as_writable_bytes(std::span(out)));
  if (!written) {
    return {};
  }
  out.resize(*written);
  return out;
}

/// What espp's Subscriber does with a received payload.
template <class T> std::expected<T, cdr::error> decode(const Bytes &data) {
  return cdr::deserialize<T>(std::as_bytes(std::span(data)));
}

inline bool same(float a, float b) { return bits(a) == bits(b); }

inline bool eq(const rammp::XYTwist &a, const rammp::XYTwist &b) {
  return same(a.x, b.x) && same(a.y, b.y) && same(a.twist, b.twist) && a.buttons == b.buttons;
}
inline bool eq(const rammp::DriveCommand &a, const rammp::DriveCommand &b) {
  return a.request == b.request && a.profile == b.profile && a.push_assist == b.push_assist;
}
inline bool eq(const rammp::SeatCommand &a, const rammp::SeatCommand &b) {
  return a.axis == b.axis && same(a.target, b.target);
}
inline bool eq(const rammp::SeatState &a, const rammp::SeatState &b) {
  return same(a.front_back_tilt, b.front_back_tilt) && same(a.lateral_tilt, b.lateral_tilt) &&
         same(a.elevation, b.elevation) && same(a.translation, b.translation);
}
inline bool eq(const rammp::MibStatus &a, const rammp::MibStatus &b) {
  return a.system_state == b.system_state && a.active_profile == b.active_profile &&
         eq(a.current_seat_state, b.current_seat_state) && a.error_message == b.error_message &&
         a.epoch_s == b.epoch_s && same(a.speed, b.speed) && a.utc_offset_min == b.utc_offset_min &&
         a.seq == b.seq && a.status_text == b.status_text && a.error_footer == b.error_footer;
}
inline bool eq(const rammp::Diagnostics &a, const rammp::Diagnostics &b) {
  if (a.seq != b.seq || a.items.size() != b.items.size()) {
    return false;
  }
  for (size_t i = 0; i < a.items.size(); ++i) {
    if (a.items[i].values != b.items[i].values) {
      return false;
    }
  }
  return true;
}
inline bool eq(const rammp::UInt32 &a, const rammp::UInt32 &b) { return a.data == b.data; }
inline bool eq(const rammp::SelfTestReport &a, const rammp::SelfTestReport &b) {
  return a.run_id == b.run_id && a.kind == b.kind && a.index == b.index && a.count == b.count &&
         a.result == b.result && a.value == b.value && a.lo == b.lo && a.hi == b.hi &&
         a.name == b.name && a.unit == b.unit && a.detail == b.detail;
}
inline bool eq(const rammp::MotorCommand &a, const rammp::MotorCommand &b) {
  return a.seq == b.seq && a.requested_state == b.requested_state && a.mode == b.mode &&
         a.clear_fault_req_id == b.clear_fault_req_id && same(a.position, b.position) &&
         same(a.velocity, b.velocity) && same(a.torque, b.torque) &&
         same(a.torque_limit, b.torque_limit) && same(a.vel_limit, b.vel_limit) &&
         same(a.accel_limit, b.accel_limit);
}
inline bool eq(const rammp::MotorState &a, const rammp::MotorState &b) {
  bool temps = true;
  for (size_t i = 0; i < a.temps.size(); ++i) {
    temps = temps && same(a.temps[i], b.temps[i]);
  }
  return temps && a.api_version == b.api_version && a.axis_id == b.axis_id && a.seq == b.seq &&
         a.last_cmd_seq == b.last_cmd_seq && a.state == b.state && a.mode == b.mode &&
         a.fault_code == b.fault_code && a.clear_fault_ack == b.clear_fault_ack &&
         a.vbus_measured == b.vbus_measured && a.tuning_ack == b.tuning_ack &&
         a.cmd_age_ms == b.cmd_age_ms && a.drv_status == b.drv_status &&
         a.uptime_ms == b.uptime_ms && a.fw_version == b.fw_version &&
         same(a.position, b.position) && same(a.velocity, b.velocity) &&
         same(a.torque_est, b.torque_est) && same(a.iq, b.iq) && same(a.id, b.id) &&
         same(a.vbus, b.vbus) && same(a.ibus_est, b.ibus_est) &&
         same(a.torque_limit_eff, b.torque_limit_eff) && same(a.vel_limit_eff, b.vel_limit_eff) &&
         same(a.accel_limit_eff, b.accel_limit_eff) && same(a.speed_kp, b.speed_kp) &&
         same(a.speed_ki, b.speed_ki) && same(a.hall_pll_hz, b.hall_pll_hz);
}
inline bool eq(const rammp::Header &a, const rammp::Header &b) {
  return a.stamp.sec == b.stamp.sec && a.stamp.nanosec == b.stamp.nanosec &&
         a.frame_id == b.frame_id;
}
inline bool eq(const rammp::EStop &a, const rammp::EStop &b) {
  return eq(a.header, b.header) && a.state == b.state && a.source == b.source &&
         a.reason == b.reason && a.pub_seq == b.pub_seq && a.clear_target == b.clear_target &&
         a.clear_pub_seq == b.clear_pub_seq;
}
inline bool eq(const rammp::MotorJog &a, const rammp::MotorJog &b) {
  return a.axis_id == b.axis_id && a.direction == b.direction;
}
inline bool eq(const rammp::Motors &a, const rammp::Motors &b) {
  return a.seq == b.seq &&
         std::equal(a.motors.begin(), a.motors.end(), b.motors.begin(), b.motors.end(),
                    [](const rammp::MotorSummary &x, const rammp::MotorSummary &y) {
                      return x.axis_id == y.axis_id && x.online == y.online && x.state == y.state &&
                             x.fault_code == y.fault_code && same(x.position, y.position) &&
                             same(x.velocity, y.velocity) && x.label == y.label;
                    });
}
inline bool eq(const std::vector<float> &a, const std::vector<float> &b) {
  return std::equal(a.begin(), a.end(), b.begin(), b.end(), same);
}
inline bool eq(const rammp::BatteryState &a, const rammp::BatteryState &b) {
  return eq(a.header, b.header) && same(a.voltage, b.voltage) &&
         same(a.temperature, b.temperature) && same(a.current, b.current) &&
         same(a.charge, b.charge) && same(a.capacity, b.capacity) &&
         same(a.design_capacity, b.design_capacity) && same(a.percentage, b.percentage) &&
         a.power_supply_status == b.power_supply_status &&
         a.power_supply_health == b.power_supply_health &&
         a.power_supply_technology == b.power_supply_technology && a.present == b.present &&
         eq(a.cell_voltage, b.cell_voltage) && eq(a.cell_temperature, b.cell_temperature) &&
         a.location == b.location && a.serial_number == b.serial_number;
}

/// True if a decoded text holds a byte the Python codec cannot carry unchanged: a NUL
/// (it cuts the string there) or a non-ASCII byte (it drops or replaces it).
inline bool odd_text(const std::string &s) {
  return std::any_of(s.begin(), s.end(), [](const char c) {
    return c == '\0' || static_cast<unsigned char>(c) >= 0x80U;
  });
}
template <class T> bool odd_text(const T &) { return false; }
inline bool odd_text(const rammp::MibStatus &m) {
  return odd_text(m.error_message) || odd_text(m.status_text) || odd_text(m.error_footer);
}
inline bool odd_text(const rammp::EStop &e) {
  return odd_text(e.header.frame_id) || odd_text(e.source) || odd_text(e.reason) ||
         odd_text(e.clear_target);
}
inline bool odd_text(const rammp::Motors &m) {
  return std::any_of(m.motors.begin(), m.motors.end(),
                     [](const rammp::MotorSummary &s) { return odd_text(s.label); });
}
inline bool odd_text(const rammp::BatteryState &b) {
  return odd_text(b.header.frame_id) || odd_text(b.location) || odd_text(b.serial_number);
}
inline bool odd_text(const rammp::SelfTestReport &r) {
  return odd_text(r.name) || odd_text(r.unit) || odd_text(r.detail);
}

/// splitmix64: the seeded random source for hostile bytes (TS-DET-02).
inline uint64_t next_random(uint64_t &state) {
  state += 0x9E3779B97F4A7C15ULL;
  uint64_t z = state;
  z = (z ^ (z >> 30U)) * 0xBF58476D1CE4E5B9ULL;
  z = (z ^ (z >> 27U)) * 0x94D049BB133111EBULL;
  return z ^ (z >> 31U);
}

} // namespace rtps_test
