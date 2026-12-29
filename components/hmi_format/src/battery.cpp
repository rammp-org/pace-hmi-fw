// Moved from main/main.cpp (the battery message handler, battery_low) without a change in
// output (REQ-FMT-14).

#include "hmi_format/battery.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace hmi::format {

std::optional<int32_t> battery_text(float percentage, float voltage, std::span<char> out) noexcept {
  if (std::isfinite(percentage)) {
    const int32_t pct =
        std::clamp<int32_t>(static_cast<int32_t>(std::lround(percentage * 100.0f)), 0, 100);
    snprintf(out.data(), out.size(), "%ld%%", static_cast<long>(pct));
    return pct;
  }
  if (std::isfinite(voltage)) {
    snprintf(out.data(), out.size(), "%.1f V", static_cast<double>(voltage));
    return BATTERY_NO_PERCENT;
  }
  return std::nullopt;
}

bool battery_low(int32_t percent) noexcept { return percent >= 0 && percent < BATTERY_LOW_PERCENT; }

} // namespace hmi::format
