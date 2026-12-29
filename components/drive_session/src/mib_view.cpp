// hmi::drive::MibView (drive_session/mib_view.hpp).

#include "drive_session/mib_view.hpp"

namespace hmi::drive {

using rammp::MibSystemState;

bool mcb_ready(const MibView &mib) {
  return !mib.estopped && mib.connected &&
         (mib.state == MibSystemState::IDLE || mib.state == MibSystemState::ENABLED ||
          mib.state == MibSystemState::SHARED);
}

bool seat_ready(const MibView &mib) {
  return !mib.estopped && mib.connected && mib.state == MibSystemState::IDLE;
}

bool driving(const MibView &mib) {
  return mib.connected &&
         (mib.state == MibSystemState::ENABLED || mib.state == MibSystemState::SHARED);
}

std::optional<MibSystemState> mib_mode(const MibView &mib) {
  if (mib.connected &&
      (mib.state == MibSystemState::AUTONOMOUS || mib.state == MibSystemState::ESTOP ||
       mib.state == MibSystemState::PUSH_ASSIST)) {
    return mib.state;
  }
  return std::nullopt;
}

} // namespace hmi::drive
