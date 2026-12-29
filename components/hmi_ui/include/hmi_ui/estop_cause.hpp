#pragma once
// What the e-stop subject holds.

#include <cstdint>

namespace hmi::ui {

/// Why the e-stop bars driving; NONE unless something does.
enum class EStopCause : int32_t {
  NONE = 0,
  LOCAL = 1,   ///< this HMI's switch; held until the MIB clears it
  REMOTE = 2,  ///< the MIB says the stop is latched
  FAULT = 3,   ///< the switch input is not armed: no switch, no driving
  NO_LINK = 4, ///< rammp::kEStopNeedsMib and no EStop from the MIB
};

} // namespace hmi::ui
