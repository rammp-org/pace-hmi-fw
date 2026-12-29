// Moved from main/main.cpp (motor_state_name) without a change in output (REQ-FMT-15).

#include "hmi_format/motor.hpp"

#include "text_writer.hpp"

namespace hmi::format {

void motor_state_text(bool online, MotorState state, uint8_t fault_code,
                      std::span<char> out) noexcept {
  detail::TextWriter text(out);
  if (!online) {
    text.put_text("OFF");
    return;
  }
  switch (state) {
  case MotorState::DISARMED:
    text.put_text("DIS");
    return;
  case MotorState::ARMED:
    text.put_text("ARM");
    return;
  case MotorState::SAFE_STOPPING:
    text.put_text("STP");
    return;
  case MotorState::HOLDING:
    text.put_text("HLD");
    return;
  case MotorState::FAULT:
    text.put_char('F');
    text.put_unsigned(fault_code);
    return;
  }
  text.put_char('?'); // a state from a newer MIB
  text.put_unsigned(static_cast<uint8_t>(state));
}

} // namespace hmi::format
