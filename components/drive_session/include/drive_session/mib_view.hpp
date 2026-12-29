#pragma once
// hmi::drive::MibView: what the HMI knows of the MIB at one moment, and what follows from it.

#include <optional>

#include "hmi_rtps_spec.hpp"

namespace hmi::drive {

/// What the HMI knows of the MIB, read live.
struct MibView {
  bool connected;              ///< MibStatus is arriving
  bool estopped;               ///< the e-stop is engaged here or remotely, or not known to be clear
  rammp::MibSystemState state; ///< the last one received: old news unless `connected`
};

/// Is the MCB currently telling us the chair is fit to drive, or to move the seat? Requires a live
/// link as well as an OK state: if the status is stale we do not KNOW the state,
/// and "unknown" is not "known good" on a device that moves someone. SHARED is
/// driving from the Drive screen, with another node blending in.
[[nodiscard]] bool mcb_ready(const MibView &mib);

/// The MIB disables manual seat control while it is driving, so the seat screen asks for
/// more than mcb_ready(): IDLE exactly. INITIALIZING and ERROR are barred by both.
[[nodiscard]] bool seat_ready(const MibView &mib);

/// Whether the chair drives: ENABLED or SHARED, with a live link.
[[nodiscard]] bool driving(const MibView &mib);

/// AUTONOMOUS, ESTOP or PUSH_ASSIST, live: the MIB modes that stop the user driving and are not
/// faults, so they get their own banner. Empty for anything else, or with the link down.
[[nodiscard]] std::optional<rammp::MibSystemState> mib_mode(const MibView &mib);

} // namespace hmi::drive
