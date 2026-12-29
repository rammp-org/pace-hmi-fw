// L1 cases for the battery and motor-state texts (REQ-FMT-14, REQ-FMT-15): what they read, and
// the same bytes as the pre-move code over every state and a sweep of levels and voltages.

#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>

#include "hmi_format/battery.hpp"
#include "hmi_format/motor.hpp"
#include "legacy_format.hpp"
#include "test_case.hpp"

namespace {

constexpr float kNan = std::numeric_limits<float>::quiet_NaN();
constexpr float kInf = std::numeric_limits<float>::infinity();

void check_battery(float percentage, float voltage) {
  char want[12];
  char got[12];
  std::memset(want, '#', sizeof(want));
  std::memset(got, '#', sizeof(got));
  int32_t want_pct = 99;
  const bool want_shown = legacy::battery_text({percentage, voltage}, want_pct, want);
  const auto pct = hmi::format::battery_text(percentage, voltage, got);
  TEST_ASSERT_EQUAL(want_shown, pct.has_value());
  if (pct) {
    TEST_ASSERT_EQUAL_INT32(want_pct, *pct);
  }
  TEST_ASSERT_EQUAL_CHAR_ARRAY(want, got, sizeof(want));
}

} // namespace

TEST_CASE("FMT-201 the battery reads its percentage, else its voltage, else nothing",
          "[hmi_format][battery]") {
  char text[12] = "before";
  TEST_ASSERT_EQUAL_INT32(63, hmi::format::battery_text(0.63f, 25.1f, text).value_or(99));
  TEST_ASSERT_EQUAL_STRING("63%", text);
  TEST_ASSERT_EQUAL_INT32(100, hmi::format::battery_text(1.7f, 25.1f, text).value_or(99));
  TEST_ASSERT_EQUAL_STRING("100%", text);
  TEST_ASSERT_EQUAL_INT32(0, hmi::format::battery_text(-0.2f, 25.1f, text).value_or(99));
  TEST_ASSERT_EQUAL_STRING("0%", text);
  TEST_ASSERT_EQUAL_INT32(hmi::format::BATTERY_NO_PERCENT,
                          hmi::format::battery_text(kNan, 25.1f, text).value_or(99));
  TEST_ASSERT_EQUAL_STRING("25.1 V", text);
  TEST_ASSERT_FALSE(hmi::format::battery_text(kNan, kInf, text).has_value());
  TEST_ASSERT_EQUAL_STRING("25.1 V", text);
}

TEST_CASE("FMT-202 the battery's text, level and warning are the pre-move code's",
          "[hmi_format][battery]") {
  for (int i = -3000; i <= 3000; i++) {
    const float v = static_cast<float>(i) / 1000.0f;
    check_battery(v, 24.0f);
    check_battery(kNan, v * 20.0f);
    check_battery(kInf, v * 1.0e6f); // longer than the buffer: cut
  }
  check_battery(kNan, kNan);
  check_battery(-kInf, -kInf);
  for (int32_t pct = -5; pct <= 105; pct++) {
    TEST_ASSERT_EQUAL(legacy::battery_low(pct), hmi::format::battery_low(pct));
  }
}

TEST_CASE("FMT-203 a motor row's short name", "[hmi_format][motor]") {
  using hmi::format::MotorState;
  char text[8];
  hmi::format::motor_state_text(false, MotorState::FAULT, 3, text);
  TEST_ASSERT_EQUAL_STRING("OFF", text);
  hmi::format::motor_state_text(true, MotorState::HOLDING, 3, text);
  TEST_ASSERT_EQUAL_STRING("HLD", text);
  hmi::format::motor_state_text(true, MotorState::FAULT, 12, text);
  TEST_ASSERT_EQUAL_STRING("F12", text);
  hmi::format::motor_state_text(true, static_cast<MotorState>(9), 0, text);
  TEST_ASSERT_EQUAL_STRING("?9", text);
}

TEST_CASE("FMT-204 a motor row's short name is the pre-move code's for every state and fault",
          "[hmi_format][motor]") {
  for (unsigned state = 0; state <= UINT8_MAX; state++) {
    for (unsigned fault = 0; fault <= UINT8_MAX; fault++) {
      for (const bool online : {false, true}) {
        std::array<char, 8> want{};
        std::array<char, 8> got{};
        legacy::motor_state_name({.online = static_cast<uint8_t>(online ? 1 : 0),
                                  .state = static_cast<legacy::BoardState>(state),
                                  .fault_code = static_cast<uint8_t>(fault)},
                                 want.data(), want.size());
        hmi::format::motor_state_text(online, static_cast<hmi::format::MotorState>(state),
                                      static_cast<uint8_t>(fault), got);
        TEST_ASSERT_EQUAL_STRING(want.data(), got.data());
      }
    }
  }
}
