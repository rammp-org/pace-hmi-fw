#pragma once
// The motor debug rows' short name: the board's state. Plain C++, no LVGL (CS-UI-03).

#include <cstdint>
#include <span>

namespace hmi::format {

/// A motor board's state, in the shared spec's BoardState order (main.cpp asserts it).
enum class MotorState : uint8_t {
  DISARMED,
  ARMED,
  SAFE_STOPPING,
  HOLDING,
  FAULT,
};

/// @brief The state's short name: "OFF" offline, else "DIS", "ARM", "STP", "HLD", "F" and the
/// fault code, or "?" and the number of a state it does not know.
/// @param online whether the MIB heard from the board recently; false = the rest is stale
/// @param state the board's state
/// @param fault_code the board's fault code, shown in FAULT
/// @param out the buffer the text goes into, always terminated (unless it is empty)
void motor_state_text(bool online, MotorState state, uint8_t fault_code,
                      std::span<char> out) noexcept;

} // namespace hmi::format
