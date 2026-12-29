#pragma once
// Colours the views use that are not in the SquareLine theme.

#include <cstdint>

namespace hmi::ui {

/// Not a fault, but look at it: the network is up and nothing peers, or the battery is low.
inline constexpr uint32_t STATUS_ORANGE = 0xFF8C00;

} // namespace hmi::ui
