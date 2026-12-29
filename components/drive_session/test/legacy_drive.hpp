#pragma once
// The release's drive logic (legacy_drive.cpp), as the tests drive it: the same operations as
// NewSide in test_drive_session.cpp, and everything that comes out of both.

#include <array>
#include <cstdint>
#include <vector>

#include "drive_session/drive_host.hpp"

namespace drive_test {

using hmi::drive::Screen;

/// What the rest of the firmware knows when an operation runs. The same for both sides.
struct Inputs {
  int64_t now_us = 0;
  int mib_state = 0; ///< a MibSystemState, or a value it does not have
  int link = 0;      ///< a LinkState; CONNECTED is the only one that counts
  int estop = 0;     ///< an EStopCause; 0 is none
  bool swivel = false;
};

inline constexpr int LINK_CONNECTED = 4;

/// One call out: 'P' a DriveCommand (request, push assist), 'B' a banner (which, how long),
/// 'F' the refusal's sound and buzz, 'C' the unlock's click, 'M' the menu, 'S' a screen load.
struct Event {
  char kind;
  int a;
  int b;
  bool operator==(const Event &) const = default;
};

/// Everything that can be seen from outside after an operation.
struct Seen {
  std::vector<Event> events;
  Screen screen = Screen::LOCKED;
  bool menu = false;
  bool locked = true;
  bool ring_waiting = false;
  bool ring_open = false;
  bool timer = false;
  bool drives = false;
  int seat = 0; ///< 0 none, 1 seat, 2 swivel
  bool wait_centre = false;
  bool menu_on_arrival = false;
  bool operator==(const Seen &) const = default;
};

/// What the user, the MIB and the clock can do.
enum class Op : uint8_t {
  TICK,             ///< the 250 ms poll
  UNLOCK_HOLD,      ///< the hold that asks to drive completes, if it applies
  UNLOCK_CALL,      ///< the same, whether it applies or not
  EXIT_HOLD,        ///< the hold that asks to stop completes
  MENU_KEY,         ///< the burger key
  HOME_KEY,         ///< the band's DRIVE cell
  PROFILE,          ///< a drive profile tapped
  PUSH_ASSIST_TILE, ///< push assist asked for
  PUSH_ASSIST_EXIT, ///< the stick task: the input that ends push assist
  WRONG_INPUT,      ///< the input that does not
  TIMER,            ///< the second after an unlock is over
  SHOWN,            ///< a screen that fades in becomes the active one
  GO_SEAT,
  GO_SEAT_CONTROL,
  GO_OTHER,
  COUNT,
};

/// The release's code does `op`. Its state lives in statics: one HMI for the whole program.
void legacy_do(const Inputs &in, Op op);
/// What came out of it since the last call.
Seen legacy_seen();

} // namespace drive_test
