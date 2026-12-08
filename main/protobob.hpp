#pragma once
// ProtoBOB: the drive screen for testing the Lift Drive base and the STEM seat together
// (Skunk Works > ProtoBOB switches it in; the regular Drive screen stays the main one).
//
// The chair's states, as this screen sees them (main.cpp owns the state machine):
//   Locked  - the regular Locked screen. Holding the stick forward releases the brakes
//             (BaseCommand RELEASE_BRAKES) instead of asking to drive.
//   Active  - brakes released, not driving: this screen. The stick does nothing; the base
//             poses and the seat / swivel moves work.
//   Driving - Drive was confirmed and the MIB is ENABLED: the stick drives, on either page.
//             Base moves are greyed; seat moves work if Skunk Works > Seat while driving is on
//             (Inputs::seat_while_driving). DRIVING (the same button) goes back to Active.
// Starting anything (Drive, a pose or height, Go to target, Turn seat) is press and hold: the
// button fills with blue over kConfirmMs, and the move then runs on its own -- the screen resends
// it every kTickMs until the base reports its end (the base's 300 ms dead-man still guards the
// link). It ends early on its own button pressed again, Stop, the stick's top button, the menu
// key, the stick pushed (base moves) or the conditions going. Stop -- or the stick's top button --
// stops everything and engages the brakes: back to Locked, where the hold is needed again.
//
// Built in code, not in SquareLine: it is a test screen, and components/ui is the
// SquareLine export (never edited by hand). Its look is AT Dev's (2026-12-04): white ground,
// black type, AT Dev blue (#6BA8F8) for what is on or chosen, red only for the brake and
// refusals, Plus Jakarta Sans (main/protobob_fonts). Fixed colours: it keeps that look in either
// SquareLine theme, while every other screen keeps the theme's. It draws its own top line and
// status card in place of the TopBar and DriveBand, and keeps the MenuKey (restyled) and the
// MenuOverlay. Depends on LVGL and components/ui only, so it also runs on a PC (the virtual
// joystick, scripts/virtual_chair).
#include <cstdint>

#include "lvgl.h"

#include "base_message.hpp"

namespace protobob {

enum class Phase : uint8_t {
  Active,  ///< brakes released, not driving
  Driving, ///< the MIB is ENABLED: the stick drives
};

/// What the screen asks for. All run on the LVGL task.
struct Hooks {
  void (*enable)() = nullptr;    ///< ENABLE pressed in Active: ask the MIB to drive
  void (*drive_off)() = nullptr; ///< DRIVE ON pressed in Driving: stop driving, brakes stay off
  void (*brake)() = nullptr;     ///< DISABLE / BRAKE: stop everything, brakes on
  /// Move senders (resent every tick while the move runs; NONE / STOP once to end it early).
  bool (*publish_base_pose)(rammp::BasePose pose, uint8_t height_in, uint8_t seq) = nullptr;
  bool (*publish_seat_move)(const rammp::SeatMoveCommand &cmd) = nullptr;
  void (*refused)() = nullptr;   ///< a greyed control was pressed: the refusal click
  void (*confirmed)() = nullptr; ///< a hold filled (something starts), or a running move tapped off
};

/// The parts main.cpp binds to its shared subjects and navigation, as it does for the
/// SquareLine screens' own (bind_status_panel, nav_attach_chrome, ...).
struct Screen {
  lv_obj_t *screen = nullptr;
  lv_obj_t *top_bar = nullptr;      ///< nullptr: the screen draws its own top line
  lv_obj_t *band = nullptr;         ///< nullptr: the status card stands in for the DriveBand
  lv_obj_t *clock = nullptr;        ///< "HH:MM" (bind to the clock subject)
  lv_obj_t *banner = nullptr;       ///< ErrorBanner over the body (hidden until needed)
  lv_obj_t *key = nullptr;          ///< MenuKey
  lv_obj_t *overlay = nullptr;      ///< MenuOverlay
  lv_obj_t *speed_value = nullptr;  ///< "N.N" (speed_label_observer)
  lv_obj_t *mode_buttons[2] = {};   ///< Slow (LOW), Fast (HIGH) (bind_drive_profile_button)
};

/// Builds the screen (not loaded). Call once; destroy() after it has been unloaded.
Screen create(const Hooks &hooks);
void destroy();
lv_obj_t *screen(); ///< nullptr when not built

/// What main.cpp knows, every tick.
struct Inputs {
  Phase phase = Phase::Active;
  bool linked = false; ///< the RTPS link is CONNECTED (the top line's "Linked")
  /// Base moves (and Drive) may start: the link is up, the MIB is idle (Active), the brakes
  /// are off and there is no e-stop. Driving greys the base moves by itself.
  bool can_move = false;
  /// Seat moves may start or go on: as can_move, but driving too when seat_while_driving.
  bool can_seat = false;
  /// Skunk Works > Seat while driving: the seat page works while driving.
  bool seat_while_driving = false;
  /// The stick is off centre (outside its dead zones): a running base move stops.
  bool stick_moved = false;
  /// Why not, one short line for the page (nullptr when can_move, or no reason to give).
  const char *blocked = nullptr;
  /// Something that just went wrong ("Drive not granted: ..."), shown first on either page.
  const char *notice = nullptr;
  bool base_fresh = false;
  const rammp::BaseStatus *base = nullptr; ///< latest; may be stale (base_fresh)
  bool seat_fresh = false;
  const rammp::SeatMoveStatus *seat = nullptr;
};

/// LVGL task, every kTickMs: refreshes the screen from `in` and resends the running move.
void tick(const Inputs &in);
inline constexpr uint32_t kTickMs = 100;     ///< = the move resend period
inline constexpr uint32_t kConfirmMs = 1000; ///< press and hold this long to start something

/// A move is running, or a button is being held to start one.
bool holding();
/// Ends whatever is running or being held, now (a NONE / STOP goes out at once).
void release_all();

// ---- seat map geometry (shared with the renderer test) ----
struct Mm {
  float x; ///< forward of the seat's CAD home, mm
  float y; ///< above it, mm
};
bool seat_point_ok(Mm p);       ///< inside the seat's operable region (routes stay inside)
Mm seat_pull_in(Mm p);          ///< p, or pulled toward home until inside (3 mm margin)
enum class SeatPreset : uint8_t { Home, MaxUp, MaxFwd, MaxRev };
Mm seat_preset(SeatPreset preset); ///< home, or the region's edge up / fwd / back from it (Rev E)

} // namespace protobob
