#pragma once
// GOLDEN tables: what the Internet screen's text helpers gave before they moved out of main/,
// recorded from the verbatim copies in legacy_screens.cpp (fmt 12.1 from espp's format.hpp).
// Frozen: a failing row is a behaviour change in the code under test, never a reason to edit
// this file (CORE never-list).

#include <array>
#include <cstddef>
#include <cstdint>

namespace fmt_test {

struct SignalGolden {
  bool has_rssi;
  int rssi_dbm;
  const char *text;
};

struct RowSignalGolden {
  bool secured;
  int rssi_dbm;
  const char *text;
};

// main_refresh's signal text; has_value false is no RSSI
inline constexpr SignalGolden SIGNAL_GOLDEN[] = {
    {false, 0, "--"},
    {true, 0, "0 dBm"},
    {true, -1, "-1 dBm"},
    {true, -45, "-45 dBm"},
    {true, -67, "-67 dBm"},
    {true, -100, "-100 dBm"},
    {true, 5, "5 dBm"},
    {true, 127, "127 dBm"},
    {true, -128, "-128 dBm"},
    {true, INT32_MIN, "-2147483648 dBm"},
    {true, 2147483647, "2147483647 dBm"},
};

// networks_fill's row signal text
inline constexpr RowSignalGolden ROW_SIGNAL_GOLDEN[] = {
    {true, 0, "0 dBm"},
    {true, -1, "-1 dBm"},
    {true, -45, "-45 dBm"},
    {true, -67, "-67 dBm"},
    {true, -100, "-100 dBm"},
    {true, 5, "5 dBm"},
    {true, 127, "127 dBm"},
    {true, -128, "-128 dBm"},
    {true, INT32_MIN, "-2147483648 dBm"},
    {true, 2147483647, "2147483647 dBm"},
    {false, 0, "open  0 dBm"},
    {false, -1, "open  -1 dBm"},
    {false, -45, "open  -45 dBm"},
    {false, -67, "open  -67 dBm"},
    {false, -100, "open  -100 dBm"},
    {false, 5, "open  5 dBm"},
    {false, 127, "open  127 dBm"},
    {false, -128, "open  -128 dBm"},
    {false, INT32_MIN, "open  -2147483648 dBm"},
    {false, 2147483647, "open  2147483647 dBm"},
};

} // namespace fmt_test
