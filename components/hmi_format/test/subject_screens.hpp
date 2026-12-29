#pragma once
// The Internet screen's text helpers under test, behind one seam so the golden cases never
// change: the hmi_format component, called the way main/ calls it (a buffer of the header's
// size, then the text).

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>

#include "hmi_format/net.hpp"

namespace sut {

inline std::string signal_text(std::optional<int> rssi_dbm) {
  std::array<char, hmi::format::SIGNAL_TEXT_SIZE> text{};
  hmi::format::signal_text(rssi_dbm, text);
  return text.data();
}

inline std::string net_row_signal_text(bool secured, int rssi_dbm) {
  std::array<char, hmi::format::ROW_SIGNAL_TEXT_SIZE> text{};
  hmi::format::net_row_signal_text(secured, rssi_dbm, text);
  return text.data();
}

} // namespace sut
