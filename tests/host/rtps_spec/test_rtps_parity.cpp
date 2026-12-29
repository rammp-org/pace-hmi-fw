// L1 parity of the host codec, scripts/rammp_rtps.py, with the firmware's C++ (cases
// RTPS-060..RTPS-067; TS-UNIT-04, CS-CFG-03). rammp_rtps.py scrapes the headers at import
// and keeps its own copy of each message layout (MSG_*) and of the seat rounding rule
// (SeatAxis.parse); parity.py writes what it sees into py_spec.inc at build time.
//
// Both directions of the codec, per message vector: C++ encode == Python encode (byte for
// byte), C++ decodes the Python bytes to the values, and Python decodes those same bytes -
// which the case has just shown are the C++ bytes - to the values.
//
// Where the two disagree today, the disagreement is pinned by name or by count, and every
// one must fall in a known class; an unexplained one fails the case.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

#include "rtps_test_util.hpp"
#include "test_case.hpp"

using namespace rtps_test;

namespace {

struct PySeatAxis {
  int id;
  const char *name, *short_name, *label;
  int32_t min_value, max_value, step;
  int decimals;
  const char *unit;
};
struct PyDiagItem {
  int id;
  const char *name, *short_name, *label;
  std::array<const char *, 3> units;
  std::array<int, 3> decimals;
};
struct PyNamed {
  const char *name;
  long long value;
};
struct PyText {
  const char *name, *text;
};
struct PySeatParse {
  int axis;
  const char *text;
  int32_t raw;
};
struct PySeatFormat {
  int axis;
  int32_t raw;
  const char *text;
};
template <class T> struct Vec {
  const char *name;
  T value;
  Bytes py_bytes;
  bool py_ok;
  T py_decoded;
};
enum class Msg {
  XYTwist,
  DriveCommand,
  SeatCommand,
  MibStatus,
  Diagnostics,
  UInt32,
  SelfTestReport,
  EStop,
  MotorJog,
  Motors,
  BatteryState
};
struct Hostile {
  Msg msg;
  const char *name;
  Bytes data;
  bool py_ok;
  Bytes py_reencoded;
};

#include "py_spec.inc"

bool text_eq(const char *a, const char *b) { return std::string_view{a} == std::string_view{b}; }

template <class T, size_t N> void check_vectors(const Vec<T> (&vecs)[N]) {
  for (const Vec<T> &v : vecs) {
    TEST_ASSERT_TRUE_MESSAGE(encode(v.value) == v.py_bytes, v.name); // same bytes
    const auto back = decode<T>(v.py_bytes);
    TEST_ASSERT_TRUE_MESSAGE(back.has_value(), v.name); // C++ reads Python's bytes
    TEST_ASSERT_TRUE_MESSAGE(eq(v.value, *back), v.name);
    TEST_ASSERT_TRUE_MESSAGE(v.py_ok, v.name); // Python reads C++'s bytes
    TEST_ASSERT_TRUE_MESSAGE(eq(v.value, v.py_decoded), v.name);
  }
}

struct Tally {
  size_t agree = 0;     // same verdict, same value
  size_t header = 0;    // C++ accepts a header Python refuses (BE, XCDR2, ...)
  size_t no_nul = 0;    // Python accepts a string without its NUL; C++ refuses
  size_t text = 0;      // both accept; Python cuts at a NUL or drops non-ASCII bytes
  size_t snan = 0;      // both accept; Python quiets a signalling NaN (float32 -> double)
  size_t bool_byte = 0; // both accept; C++ reads a bool octet > 1 as true, Python keeps it
  size_t unexplained = 0;
};

/// True if `a` and `b` differ only in 4-byte words that are NaN in both: XCDR1 aligns a
/// float to 4 from the first payload byte, so such a word is one float field.
bool differ_only_in_nans(const Bytes &a, const Bytes &b) {
  if (a.size() != b.size()) {
    return false;
  }
  for (size_t i = 4; i < a.size(); ++i) {
    if (a[i] != b[i]) {
      const size_t word = 4 + ((i - 4) / 4) * 4;
      if (word + 4 > a.size()) {
        return false;
      }
      uint32_t wa = 0;
      uint32_t wb = 0;
      std::memcpy(&wa, &a[word], 4);
      std::memcpy(&wb, &b[word], 4);
      if (!std::isnan(F(wa)) || !std::isnan(F(wb))) {
        return false;
      }
    }
  }
  return true;
}

/// True if every byte that differs is 1 from C++ and more than 1 from Python.
bool differ_only_in_bools(const Bytes &cpp, const Bytes &py) {
  return std::equal(cpp.begin(), cpp.end(), py.begin(), py.end(),
                    [](uint8_t c, uint8_t p) { return c == p || (c == 1 && p > 1); });
}

template <class T> void classify(const Hostile &h, Tally &t) {
  const auto cpp = decode<T>(h.data);
  if (cpp.has_value() == h.py_ok) {
    if (!h.py_ok || encode(*cpp) == h.py_reencoded) {
      ++t.agree;
    } else if (odd_text(*cpp)) {
      ++t.text;
    } else if (differ_only_in_nans(encode(*cpp), h.py_reencoded)) {
      ++t.snan;
    } else if (std::is_same_v<T, rammp::BatteryState> &&
               differ_only_in_bools(encode(*cpp), h.py_reencoded)) {
      ++t.bool_byte; // `present` is the one bool the host codec reads as a plain octet
    } else {
      ++t.unexplained;
      std::printf("RTPS-064 unexplained value difference: %s\n", h.name);
    }
  } else if (cpp.has_value() && !(h.data[0] == 0x00 && h.data[1] == 0x01)) {
    ++t.header;
  } else if (!cpp.has_value() && cpp.error().code == cdr::errc::invalid_string) {
    ++t.no_nul;
  } else {
    ++t.unexplained;
    std::printf("RTPS-064 unexplained verdict difference: %s (C++ %s, Python %s)\n", h.name,
                cpp ? "accepts" : "rejects", h.py_ok ? "accepts" : "rejects");
  }
}

} // namespace

TEST_CASE("RTPS-060 the host codec's seat axis and diagnostics tables match the firmware's",
          "[rtps_parity][safety]") {
  TEST_ASSERT_EQUAL_size_t(rammp::kSeatAxes.size(), std::size(py::kSeatAxes));
  for (size_t i = 0; i < rammp::kSeatAxes.size(); ++i) {
    const rammp::SeatAxisSpec &c = rammp::kSeatAxes[i];
    const PySeatAxis &p = py::kSeatAxes[i];
    TEST_ASSERT_EQUAL_INT(static_cast<int>(rammp::index_of(c.id)), p.id);
    TEST_ASSERT_TRUE(text_eq(c.short_name, p.short_name) && text_eq(c.label, p.label));
    TEST_ASSERT_TRUE(text_eq(c.unit, p.unit));
    TEST_ASSERT_EQUAL_INT32(c.min_value, p.min_value);
    TEST_ASSERT_EQUAL_INT32(c.max_value, p.max_value);
    TEST_ASSERT_EQUAL_INT32(c.step, p.step);
    TEST_ASSERT_EQUAL_INT(c.decimals, p.decimals);
  }
  constexpr std::array kAxisNames{"FRONT_BACK_TILT", "LATERAL_TILT", "ELEVATION", "TRANSLATION"};
  for (size_t i = 0; i < kAxisNames.size(); ++i) {
    TEST_ASSERT_EQUAL_STRING(kAxisNames[i], py::kSeatAxes[i].name);
  }
  TEST_ASSERT_EQUAL_size_t(rammp::kDiagItems.size(), std::size(py::kDiagItems));
  for (size_t i = 0; i < rammp::kDiagItems.size(); ++i) {
    const rammp::DiagSpec &c = rammp::kDiagItems[i];
    const PyDiagItem &p = py::kDiagItems[i];
    TEST_ASSERT_EQUAL_INT(static_cast<int>(c.id), p.id);
    TEST_ASSERT_TRUE(text_eq(c.short_name, p.short_name) && text_eq(c.label, p.label));
    for (size_t f = 0; f < rammp::kDiagFields; ++f) {
      TEST_ASSERT_TRUE(text_eq(c.unit[f], p.units[f]));
      TEST_ASSERT_EQUAL_INT(c.decimals[f], p.decimals[f]);
    }
  }
}

TEST_CASE("RTPS-061 the host codec's enums, topics, types and numbers match the firmware's",
          "[rtps_parity][safety]") {
  const std::array<PyNamed, 54> enums{{
      {"BOARD_STATE_ARMED", static_cast<long long>(rammp::BoardState::ARMED)},
      {"BOARD_STATE_DISARMED", static_cast<long long>(rammp::BoardState::DISARMED)},
      {"BOARD_STATE_FAULT", static_cast<long long>(rammp::BoardState::FAULT)},
      {"BOARD_STATE_HOLDING", static_cast<long long>(rammp::BoardState::HOLDING)},
      {"BOARD_STATE_SAFE_STOPPING", static_cast<long long>(rammp::BoardState::SAFE_STOPPING)},
      {"BUTTONS_JOYSTICK", static_cast<long long>(rammp::Buttons::JOYSTICK)},
      {"BUTTONS_NONE", static_cast<long long>(rammp::Buttons::NONE)},
      {"CONTROL_MODE_COAST", static_cast<long long>(rammp::ControlMode::COAST)},
      {"CONTROL_MODE_HOLD", static_cast<long long>(rammp::ControlMode::HOLD)},
      {"CONTROL_MODE_POSITION", static_cast<long long>(rammp::ControlMode::POSITION)},
      {"CONTROL_MODE_TORQUE", static_cast<long long>(rammp::ControlMode::TORQUE)},
      {"CONTROL_MODE_VELOCITY", static_cast<long long>(rammp::ControlMode::VELOCITY)},
      {"DRIVE_PROFILE_HIGH", static_cast<long long>(rammp::DriveProfile::HIGH)},
      {"DRIVE_PROFILE_LOW", static_cast<long long>(rammp::DriveProfile::LOW)},
      {"DRIVE_PROFILE_NORMAL", static_cast<long long>(rammp::DriveProfile::NORMAL)},
      {"DRIVE_REQUEST_AUTONOMOUS", static_cast<long long>(rammp::DriveRequest::AUTONOMOUS)},
      {"DRIVE_REQUEST_DISABLE", static_cast<long long>(rammp::DriveRequest::DISABLE)},
      {"DRIVE_REQUEST_ENABLE", static_cast<long long>(rammp::DriveRequest::ENABLE)},
      {"DRIVE_REQUEST_SHARED", static_cast<long long>(rammp::DriveRequest::SHARED)},
      {"ESTOP_STATE_ENGAGED", static_cast<long long>(rammp::EStopState::ENGAGED)},
      {"ESTOP_STATE_NOT_ENGAGED", static_cast<long long>(rammp::EStopState::NOT_ENGAGED)},
      {"FAULT_CODE_DRV_FAULT", static_cast<long long>(rammp::FaultCode::DRV_FAULT)},
      {"FAULT_CODE_ENCODER", static_cast<long long>(rammp::FaultCode::ENCODER)},
      {"FAULT_CODE_HALL", static_cast<long long>(rammp::FaultCode::HALL)},
      {"FAULT_CODE_NONE", static_cast<long long>(rammp::FaultCode::NONE)},
      {"FAULT_CODE_OVERCURRENT", static_cast<long long>(rammp::FaultCode::OVERCURRENT)},
      {"FAULT_CODE_OVERTEMP", static_cast<long long>(rammp::FaultCode::OVERTEMP)},
      {"FAULT_CODE_SAMPLER", static_cast<long long>(rammp::FaultCode::SAMPLER)},
      {"FAULT_CODE_STALL", static_cast<long long>(rammp::FaultCode::STALL)},
      {"FAULT_CODE_UNASSIGNED_AXIS", static_cast<long long>(rammp::FaultCode::UNASSIGNED_AXIS)},
      {"FAULT_CODE_VDS_OCP", static_cast<long long>(rammp::FaultCode::VDS_OCP)},
      {"FAULT_CODE_WATCHDOG", static_cast<long long>(rammp::FaultCode::WATCHDOG)},
      {"MIB_SYSTEM_STATE_AUTONOMOUS", static_cast<long long>(rammp::MibSystemState::AUTONOMOUS)},
      {"MIB_SYSTEM_STATE_ENABLED", static_cast<long long>(rammp::MibSystemState::ENABLED)},
      {"MIB_SYSTEM_STATE_ERROR", static_cast<long long>(rammp::MibSystemState::ERROR)},
      {"MIB_SYSTEM_STATE_ESTOP", static_cast<long long>(rammp::MibSystemState::ESTOP)},
      {"MIB_SYSTEM_STATE_IDLE", static_cast<long long>(rammp::MibSystemState::IDLE)},
      {"MIB_SYSTEM_STATE_INITIALIZING",
       static_cast<long long>(rammp::MibSystemState::INITIALIZING)},
      {"MIB_SYSTEM_STATE_PUSH_ASSIST", static_cast<long long>(rammp::MibSystemState::PUSH_ASSIST)},
      {"MIB_SYSTEM_STATE_SHARED", static_cast<long long>(rammp::MibSystemState::SHARED)},
      {"REQUESTED_STATE_ARMED", static_cast<long long>(rammp::RequestedState::ARMED)},
      {"REQUESTED_STATE_DISARMED", static_cast<long long>(rammp::RequestedState::DISARMED)},
      {"REQUESTED_STATE_ESTOP", static_cast<long long>(rammp::RequestedState::ESTOP)},
      {"REQUESTED_STATE_SAFE_STOP", static_cast<long long>(rammp::RequestedState::SAFE_STOP)},
      {"SELFTEST_KIND_FINISHED", static_cast<long long>(rammp::SelfTestKind::FINISHED)},
      {"SELFTEST_KIND_RESULT", static_cast<long long>(rammp::SelfTestKind::RESULT)},
      {"SELFTEST_KIND_STARTED", static_cast<long long>(rammp::SelfTestKind::STARTED)},
      {"SELFTEST_RESULT_FAIL", static_cast<long long>(rammp::SelfTestResult::FAIL)},
      {"SELFTEST_RESULT_PASS", static_cast<long long>(rammp::SelfTestResult::PASS)},
      {"SELFTEST_RESULT_SKIP", static_cast<long long>(rammp::SelfTestResult::SKIP)},
      {"SELFTEST_TAG_NONE", static_cast<long long>(rammp::SelfTestTag::NONE)},
      {"SELFTEST_TAG_PING", static_cast<long long>(rammp::SelfTestTag::PING)},
      {"SELFTEST_TAG_PONG", static_cast<long long>(rammp::SelfTestTag::PONG)},
      {"SELFTEST_TAG_RUN", static_cast<long long>(rammp::SelfTestTag::RUN)},
  }};
  // SeatAxis, DiagId and AxisId are not scraped: the codec has no ENUMS for them
  TEST_ASSERT_EQUAL_size_t(enums.size(), std::size(py::kEnums));
  for (size_t i = 0; i < enums.size(); ++i) {
    TEST_ASSERT_EQUAL_STRING(enums[i].name, py::kEnums[i].name);
    TEST_ASSERT_TRUE(enums[i].value == py::kEnums[i].value);
  }
  const std::array<PyText, 31> strings{{
      {"ROS_TOPIC_BASE_BATTERY_STATE", rammp::kBaseBatteryState.name},
      {"ROS_TOPIC_DRIVE_COMMAND", rammp::kDriveCommand.name},
      {"ROS_TOPIC_ESTOP", rammp::kEStop.name},
      {"ROS_TOPIC_JOYSTICK_XY_TWIST", rammp::kJoystickXYTwist.name},
      {"ROS_TOPIC_MIB_STATUS", rammp::kMibStatus.name},
      {"ROS_TOPIC_SEAT_COMMAND", rammp::kSeatCommand.name},
      {"ROS_TYPE_BATTERY_STATE", rammp::kBaseBatteryState.type},
      {"ROS_TYPE_DRIVE_COMMAND", rammp::kDriveCommand.type},
      {"ROS_TYPE_ESTOP", rammp::kEStop.type},
      {"ROS_TYPE_MIB_STATUS", rammp::kMibStatus.type},
      {"ROS_TYPE_SEAT_COMMAND", rammp::kSeatCommand.type},
      {"ROS_TYPE_XY_TWIST", rammp::kJoystickXYTwist.type},
      {"TOPIC_HMI_BRIGHTNESS", rammp::kHmiBrightness.name},
      {"TOPIC_HMI_COMMAND", rammp::kHmiCommand.name},
      {"TOPIC_HMI_COUNTER", rammp::kHmiCounter.name},
      {"TOPIC_JOYSTICK_MOTOR_JOG", rammp::kJoystickMotorJog.name},
      {"TOPIC_JOYSTICK_SEAT_COMMAND", rammp::kJoystickSeatCommand.name},
      {"TOPIC_JOYSTICK_SEAT_XY_TWIST", rammp::kJoystickSeatXYTwist.name},
      {"TOPIC_JOYSTICK_SWIVEL_XY_TWIST", rammp::kJoystickSwivelXYTwist.name},
      {"TOPIC_MCB_DIAGNOSTICS", rammp::kMcbDiagnostics.name},
      {"TOPIC_MIB_MOTORS", rammp::kMibMotors.name},
      {"TOPIC_SELFTEST_REPORT", rammp::kSelfTestReport.name},
      {"TYPE_DIAGNOSTICS", rammp::kMcbDiagnostics.type},
      {"TYPE_MOTORS", rammp::kMibMotors.type},
      {"TYPE_MOTOR_COMMAND", rammp::kAxes[0].command.type},
      {"TYPE_MOTOR_JOG", rammp::kJoystickMotorJog.type},
      {"TYPE_MOTOR_STATE", rammp::kAxes[0].state.type},
      {"TYPE_MOTOR_TUNING", rammp::kAxes[0].tuning.type},
      {"TYPE_SEAT_COMMAND", rammp::kJoystickSeatCommand.type},
      {"TYPE_SELFTEST_REPORT", rammp::kSelfTestReport.type},
      {"TYPE_UINT32", rammp::kHmiCounter.type},
  }};
  TEST_ASSERT_EQUAL_size_t(strings.size(), std::size(py::kStrings));
  for (size_t i = 0; i < strings.size(); ++i) {
    TEST_ASSERT_EQUAL_STRING(strings[i].name, py::kStrings[i].name);
    TEST_ASSERT_EQUAL_STRING(strings[i].text, py::kStrings[i].text);
  }
  const std::array<PyNamed, 31> numbers{{
      {"DIAG_FIELDS", static_cast<long long>(rammp::kDiagFields)},
      {"DIAG_PERIOD_MS", rammp::kDiagPeriod.count()},
      {"DIAG_TIMEOUT_MS", rammp::kDiagTimeout.count()},
      {"ERROR_FOOTER_LEN", static_cast<long long>(rammp::kErrorFooterLen)},
      {"ERROR_TEXT_LEN", static_cast<long long>(rammp::kErrorTextLen)},
      {"MCB_TEXT_LEN", static_cast<long long>(rammp::kMcbTextLen)},
      {"MIB_STATUS_PERIOD_MS", rammp::kMibStatusPeriod.count()},
      {"MIB_STATUS_TIMEOUT_MS", rammp::kMibStatusTimeout.count()},
      {"POWER_SUPPLY_HEALTH_COLD", rammp::kPowerSupplyHealthCold},
      {"POWER_SUPPLY_HEALTH_DEAD", rammp::kPowerSupplyHealthDead},
      {"POWER_SUPPLY_HEALTH_GOOD", rammp::kPowerSupplyHealthGood},
      {"POWER_SUPPLY_HEALTH_OVERHEAT", rammp::kPowerSupplyHealthOverheat},
      {"POWER_SUPPLY_HEALTH_OVERVOLTAGE", rammp::kPowerSupplyHealthOvervoltage},
      {"POWER_SUPPLY_HEALTH_SAFETY_TIMER_EXPIRE", rammp::kPowerSupplyHealthSafetyTimerExpire},
      {"POWER_SUPPLY_HEALTH_UNKNOWN", rammp::kPowerSupplyHealthUnknown},
      {"POWER_SUPPLY_HEALTH_UNSPEC_FAILURE", rammp::kPowerSupplyHealthUnspecFailure},
      {"POWER_SUPPLY_HEALTH_WATCHDOG_TIMER_EXPIRE", rammp::kPowerSupplyHealthWatchdogTimerExpire},
      {"POWER_SUPPLY_STATUS_CHARGING", rammp::kPowerSupplyStatusCharging},
      {"POWER_SUPPLY_STATUS_DISCHARGING", rammp::kPowerSupplyStatusDischarging},
      {"POWER_SUPPLY_STATUS_FULL", rammp::kPowerSupplyStatusFull},
      {"POWER_SUPPLY_STATUS_NOT_CHARGING", rammp::kPowerSupplyStatusNotCharging},
      {"POWER_SUPPLY_STATUS_UNKNOWN", rammp::kPowerSupplyStatusUnknown},
      {"POWER_SUPPLY_TECHNOLOGY_LIFE", rammp::kPowerSupplyTechnologyLife},
      {"POWER_SUPPLY_TECHNOLOGY_LIMN", rammp::kPowerSupplyTechnologyLimn},
      {"POWER_SUPPLY_TECHNOLOGY_LION", rammp::kPowerSupplyTechnologyLion},
      {"POWER_SUPPLY_TECHNOLOGY_LIPO", rammp::kPowerSupplyTechnologyLipo},
      {"POWER_SUPPLY_TECHNOLOGY_NICD", rammp::kPowerSupplyTechnologyNicd},
      {"POWER_SUPPLY_TECHNOLOGY_NIMH", rammp::kPowerSupplyTechnologyNimh},
      {"POWER_SUPPLY_TECHNOLOGY_UNKNOWN", rammp::kPowerSupplyTechnologyUnknown},
      {"SELFTEST_TAG_MASK", static_cast<long long>(rammp::kSelfTestTagMask)},
      {"SPEED_MAX_TENTHS", rammp::kSpeedMaxTenths},
  }};
  TEST_ASSERT_EQUAL_size_t(numbers.size(), std::size(py::kNumbers));
  for (size_t i = 0; i < numbers.size(); ++i) {
    TEST_ASSERT_EQUAL_STRING(numbers[i].name, py::kNumbers[i].name);
    TEST_ASSERT_TRUE(numbers[i].value == py::kNumbers[i].value);
  }
  // MPH_PER_MPS is a hand copy (not scraped): it must round to the same float
  TEST_ASSERT_EQUAL_HEX32(bits(rammp::kMphPerMps), bits(static_cast<float>(py::kMphPerMps)));
}

TEST_CASE("RTPS-062 joystick-to-MIB messages: same bytes from both codecs, each reads the other's",
          "[rtps_parity][safety]") {
  check_vectors(py::kXYTwist);
  check_vectors(py::kDriveCommand);
  check_vectors(py::kSeatCommand);
  check_vectors(py::kMotorJog);
  check_vectors(py::kEStop);
}

TEST_CASE("RTPS-063 MIB-to-HMI and bench messages: same bytes from both codecs, each reads the "
          "other's",
          "[rtps_parity][safety]") {
  check_vectors(py::kMibStatus);
  check_vectors(py::kDiagnostics);
  check_vectors(py::kUInt32);
  check_vectors(py::kSelfTestReport);
  check_vectors(py::kMotors);
  check_vectors(py::kBatteryState);
}

TEST_CASE("RTPS-064 hostile corpus: both codecs agree except in the known divergence classes",
          "[rtps_parity][hostile]") {
  Tally t;
  for (const Hostile &h : py::kCorpus) {
    switch (h.msg) {
    case Msg::XYTwist:
      classify<rammp::XYTwist>(h, t);
      break;
    case Msg::DriveCommand:
      classify<rammp::DriveCommand>(h, t);
      break;
    case Msg::SeatCommand:
      classify<rammp::SeatCommand>(h, t);
      break;
    case Msg::MibStatus:
      classify<rammp::MibStatus>(h, t);
      break;
    case Msg::Diagnostics:
      classify<rammp::Diagnostics>(h, t);
      break;
    case Msg::UInt32:
      classify<rammp::UInt32>(h, t);
      break;
    case Msg::SelfTestReport:
      classify<rammp::SelfTestReport>(h, t);
      break;
    case Msg::EStop:
      classify<rammp::EStop>(h, t);
      break;
    case Msg::MotorJog:
      classify<rammp::MotorJog>(h, t);
      break;
    case Msg::Motors:
      classify<rammp::Motors>(h, t);
      break;
    case Msg::BatteryState:
      classify<rammp::BatteryState>(h, t);
      break;
    }
  }
  std::printf("RTPS-064 corpus %zu: agree %zu, header %zu, no_nul %zu, text %zu, snan %zu, "
              "bool %zu, unexplained %zu\n",
              std::size(py::kCorpus), t.agree, t.header, t.no_nul, t.text, t.snan, t.bool_byte,
              t.unexplained);
  TEST_ASSERT_EQUAL_size_t(0, t.unexplained);
  // today's counts for the seeded corpus (parity.py SEED); each class is a divergence
  TEST_ASSERT_EQUAL_size_t(1690, std::size(py::kCorpus));
  // Python before 3.14 quiets a signalling NaN when it reads a float: 4 corpus entries
  TEST_ASSERT_EQUAL_size_t(1574, t.agree + t.snan);
  TEST_ASSERT_TRUE(t.snan == 0 || t.snan == 4);
  TEST_ASSERT_EQUAL_size_t(13, t.header);
  TEST_ASSERT_EQUAL_size_t(15, t.no_nul);
  TEST_ASSERT_EQUAL_size_t(87, t.text);
  TEST_ASSERT_EQUAL_size_t(1, t.bool_byte);
}

TEST_CASE("RTPS-065 divergence: the host's seat parse rounds half to even and clamps",
          "[rtps_parity][seat]") {
  // C++ has no text parse; its rule is seat_raw (half away from zero, in float, no clamp).
  // Compared as strtof -> seat_raw -> clamp to the axis range, what the HMI would send.
  std::string differ;
  for (const PySeatParse &p : py::kSeatParse) {
    const rammp::SeatAxisSpec &spec = rammp::kSeatAxes[static_cast<size_t>(p.axis)];
    const float value = std::strtof(p.text, nullptr);
    const int32_t cpp = std::clamp(rammp::seat_raw(spec, value), spec.min_value, spec.max_value);
    if (cpp != p.raw) {
      differ += std::to_string(p.axis) + ":" + p.text + "=" + std::to_string(p.raw) + "/" +
                std::to_string(cpp) + " ";
    }
  }
  std::printf("RTPS-065 axis:text=python/c++ that differ: %s\n", differ.c_str());
  // today: Python gives 122 where the HMI's rule gives 123 (12.25 is exact: a true half)
  TEST_ASSERT_EQUAL_STRING("0:12.25=122/123 0:-12.25=-122/-123 0:0.05=0/1 0:-0.05=0/-1 "
                           "1:12.25=122/123 1:-12.25=-122/-123 1:0.05=0/1 1:-0.05=0/-1 "
                           "2:12.25=122/123 2:0.05=0/1 3:12.25=122/123 3:0.05=0/1 ",
                           differ.c_str());
}

TEST_CASE("RTPS-066 the host's seat format matches seat_units printed at the row's decimals",
          "[rtps_parity][seat]") {
  for (const PySeatFormat &p : py::kSeatFormat) {
    const rammp::SeatAxisSpec &spec = rammp::kSeatAxes[static_cast<size_t>(p.axis)];
    std::array<char, 32> text{};
    std::snprintf(text.data(), text.size(), "%.*f", static_cast<int>(spec.decimals),
                  static_cast<double>(rammp::seat_units(spec, p.raw)));
    TEST_ASSERT_EQUAL_STRING(p.text, text.data());
  }
}
