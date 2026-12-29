#pragma once

#include <atomic>
#include <ctime>

#include "logger.hpp"
#include "rtps_comms.hpp"

// The time of day. The MIB sends Unix time plus its UTC offset in every MibStatus. It sets the
// system clock and the RTC, so the time keeps running through a lost link, and
// across a reboot without the MIB. Clock1 on every TopBar shows the system
// clock. No TZ is set, so the system clock simply holds the local wall time the
// MIB reported and nothing converts again.
class WallClock {
public:
  // Brings up the RTC and takes its time. False if the board cannot go on.
  bool start(espp::Logger &logger);

  // The time in a MibStatus. On the RTPS receive task.
  void note_mib_time(const rammp::MibStatus &status);

  // Whether the system clock holds a real time. Any task.
  constexpr const std::atomic<bool> *valid() const { return &valid_; }

private:
  void set(const std::tm &local); // any task

  std::atomic<bool> valid_{false};
};
