#pragma once
// The TopBar's battery: the chair's, from the MIB. Plain C++, no LVGL (CS-UI-03).

#include <cstdint>
#include <optional>
#include <span>

namespace hmi::format {

/// The level while the MIB sends a voltage but no percentage.
inline constexpr int32_t BATTERY_NO_PERCENT = -1;
/// The level with no fresh message.
inline constexpr int32_t BATTERY_UNKNOWN = -2;
/// Below this level the battery is drawn in the warning colour.
inline constexpr int32_t BATTERY_LOW_PERCENT = 20;

/// @brief What the TopBar shows for a battery message: "63%" when it has a percentage, else
/// "25.1 V" when it has a voltage.
/// @param percentage the charge, 0..1; not finite = not measured
/// @param voltage the voltage, V; not finite = not measured
/// @param out the buffer the text goes into; untouched when nothing was measured
/// @return the level, 0..100 or BATTERY_NO_PERCENT; nullopt when nothing was measured
[[nodiscard]] std::optional<int32_t> battery_text(float percentage, float voltage,
                                                  std::span<char> out) noexcept;

/// @brief Whether a level is drawn in the warning colour.
/// @param percent 0..100, BATTERY_NO_PERCENT or BATTERY_UNKNOWN
/// @return true from 0 up to BATTERY_LOW_PERCENT, without it
[[nodiscard]] bool battery_low(int32_t percent) noexcept;

} // namespace hmi::format
