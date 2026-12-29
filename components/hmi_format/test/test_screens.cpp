// L1 golden tests for the Internet screen's text helpers
// (components/hmi_format, REQ-FMT-12, REQ-FMT-13 in its README). FMT-109 and FMT-110 walk a frozen
// golden table (goldens_screens.hpp, recorded from the pre-move code) through the code under test
// (subject_screens.hpp); FMT-115 and FMT-116 compare the code under test with the pre-move code
// itself over wide sweeps. One behaviour per case.

#include <array>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <optional>
#include <span>
#include <string>

#include "goldens_screens.hpp"
#include "legacy_screens.hpp"
#include "subject_screens.hpp"
#include "test_case.hpp"

namespace {

// Says which golden row failed, so a failure points at its input.
struct Input {
  std::array<char, 96> text{};
  Input(const char *what, unsigned long long a, long long b) {
    std::snprintf(text.data(), text.size(), "%s(%llu, %lld)", what, a, b);
  }
  [[nodiscard]] const char *c_str() const { return text.data(); }
};

} // namespace

TEST_CASE("FMT-109 the WiFi signal reads N dBm, or -- without an RSSI", "[hmi_format][net]") {
  for (const auto &g : fmt_test::SIGNAL_GOLDEN) {
    const std::optional<int> rssi =
        g.has_rssi ? std::optional<int>(g.rssi_dbm) : std::optional<int>();
    const Input in("signal_text", g.has_rssi ? 1U : 0U, g.rssi_dbm);
    TEST_ASSERT_EQUAL_STRING_MESSAGE(g.text, sut::signal_text(rssi).c_str(), in.c_str());
  }
}

TEST_CASE("FMT-110 a network row reads its signal, with open in front when it has no password",
          "[hmi_format][net]") {
  for (const auto &g : fmt_test::ROW_SIGNAL_GOLDEN) {
    const Input in("net_row_signal_text", g.secured ? 1U : 0U, g.rssi_dbm);
    TEST_ASSERT_EQUAL_STRING_MESSAGE(
        g.text, sut::net_row_signal_text(g.secured, g.rssi_dbm).c_str(), in.c_str());
  }
}

// ---------------------------------------------------------------------------------------------
// FMT-115 and FMT-116: the component against the pre-move code itself (legacy_screens.cpp), byte
// for byte, over wide sweeps. Inputs come from a fixed-seed generator, so every run tries the same.

namespace {

// xorshift64*: the same sequence on every run and every host.
class Inputs {
public:
  explicit Inputs(uint64_t seed)
      : state_(seed) {}
  uint64_t next() {
    state_ ^= state_ >> 12U;
    state_ ^= state_ << 25U;
    state_ ^= state_ >> 27U;
    return state_ * 0x2545F4914F6CDD1DULL;
  }

private:
  uint64_t state_;
};

} // namespace

TEST_CASE("FMT-115 the signal texts read as before the move over wide sweeps",
          "[hmi_format][net]") {
  for (int rssi = -300; rssi <= 300; ++rssi) {
    TEST_ASSERT_EQUAL_STRING(legacy::signal_text(rssi).c_str(), sut::signal_text(rssi).c_str());
    for (bool secured : {false, true}) {
      TEST_ASSERT_EQUAL_STRING(legacy::net_row_signal_text(secured, rssi).c_str(),
                               sut::net_row_signal_text(secured, rssi).c_str());
    }
  }
  TEST_ASSERT_EQUAL_STRING(legacy::signal_text(std::nullopt).c_str(),
                           sut::signal_text(std::nullopt).c_str());
  Inputs in(115);
  for (int i = 0; i < 100000; ++i) {
    const auto rssi = static_cast<int>(static_cast<int32_t>(in.next()));
    TEST_ASSERT_EQUAL_STRING(legacy::signal_text(rssi).c_str(), sut::signal_text(rssi).c_str());
    TEST_ASSERT_EQUAL_STRING(legacy::net_row_signal_text(false, rssi).c_str(),
                             sut::net_row_signal_text(false, rssi).c_str());
  }
}

namespace {

// One text written at every buffer size from 0 to `size`: it must be the full text cut to
// size - 1 characters, terminated, with nothing written past the buffer.
template <class Write>
void check_cut(const std::string &full, std::size_t size, Write write, const char *what) {
  TEST_ASSERT_LESS_THAN_size_t_MESSAGE(size, full.size(), what); // the size holds the text
  for (std::size_t n = 0; n <= size; ++n) {
    std::array<char, 80> out{};
    out.fill('#');
    write(std::span<char>(out.data(), n));
    if (n == 0) {
      TEST_ASSERT_EQUAL_CHAR_MESSAGE('#', out.at(0), what);
      continue;
    }
    TEST_ASSERT_EQUAL_STRING_MESSAGE(full.substr(0, n - 1).c_str(), out.data(), what);
    TEST_ASSERT_EQUAL_CHAR_MESSAGE('#', out.at(n), what);
  }
}

} // namespace

TEST_CASE("FMT-116 each buffer size holds its longest text, and a shorter buffer cuts it",
          "[hmi_format][net]") {
  namespace f = hmi::format;
  constexpr int32_t I_MIN = std::numeric_limits<int32_t>::min();
  check_cut(
      legacy::signal_text(I_MIN), f::SIGNAL_TEXT_SIZE,
      [&](std::span<char> o) { f::signal_text(I_MIN, o); }, "signal_text");
  check_cut(
      legacy::net_row_signal_text(false, I_MIN), f::ROW_SIGNAL_TEXT_SIZE,
      [&](std::span<char> o) { f::net_row_signal_text(false, I_MIN, o); }, "net_row_signal_text");
}
