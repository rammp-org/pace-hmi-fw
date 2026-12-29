// hmi::drive::DriveSession (drive_session/drive_session.hpp).

#include "drive_session/drive_session.hpp"

namespace hmi::drive {

using rammp::DriveRequest;
using rammp::MibSystemState;

void DriveSession::tick() {
  follow_mib();
  // The seat stick also hangs on the MIB's state, which no navigation
  // event reports: re-read here, on the same tick.
  update_stick_gate();
  const int64_t now = host_.now_us();
  if (exit_until_us_ != 0 && now >= exit_until_us_) {
    // Asked to stop and the chair is still driving. Say so and stay put: the screen
    // has to keep agreeing with the chair, however much the user wants to leave. The
    // request stays latched, so a stop granted later is still their doing.
    exit_until_us_ = 0;
    exit_then_menu_ = false; // refused: no menu, even if it stops later
    host_.raise_banner(Refusal::EXIT);
  }
  if (warn_at_us_ != 0 && now >= warn_at_us_) {
    // A MibStatus has been and gone and the chair still is not driving. That is as
    // much as can be known this early, and it is enough to say so.
    warn_at_us_ = 0;
    host_.raise_banner(Refusal::DRIVE_NOT_GRANTED);
  }
  if (give_up_at_us_ != 0 && now >= give_up_at_us_) {
    // Long since told the user; this is only about not leaving a live request behind.
    give_up_at_us_ = 0;
    ask(DriveRequest::DISABLE);
  }
  push_assist_tick();
}

// The DriveScreen is a view of one fact: the MIB is driving. It opens whenever
// MibStatus says ENABLED or SHARED and closes as soon as it stops saying so, whoever asked --
// this firmware's own DriveCommand is only how it asks the MIB to get there, and the
// MIB can enter or leave driving without being asked. Anything else lets the screen
// disagree with the chair, which is the one thing it must never do.
void DriveSession::follow_mib() {
  const MibView mib = host_.mib();
  const bool locked = host_.locked();
  // Push assist is a screen of its own, the Locked one with the mode's banner, and it
  // is left only through the MIB: whatever else was up goes, the menu with it.
  if (mib.connected && locked && mib.state == MibSystemState::PUSH_ASSIST &&
      (host_.screen() != Screen::LOCKED || host_.menu_open())) {
    host_.go_home();
    return;
  }
  if (driving(mib) && locked) {
    unlock();
    return;
  }
  if (!driving(mib) && !locked) {
    chair_stopped(mib);
    return;
  }
  // The seat screen needs the MCB as much as driving does. Losing it there is
  // a way out, not a screen left looking live: home, with the reason.
  const Screen screen = host_.screen();
  if ((screen == Screen::SEAT || screen == Screen::SEAT_CONTROL) && !mcb_ready(mib)) {
    host_.go_home();
    host_.raise_banner(Refusal::SEAT);
    return;
  }
  // Asked, and the answer window has passed without ENABLED: the refusal is on
  // the banner (tick), so the ring stops going round.
  if (locked && host_.ring_waiting() && warn_at_us_ == 0) {
    host_.ring_rest();
  }
}

// The chair drives: the HMI has to say so, asked or not. The screen stays
// where it is -- spec V2 keeps drive ACTIVE across the menu and the other
// screens, and the stick only drives from Drive (update_stick_gate) -- but
// coming from Locked, the unlock plays and Drive follows: spec 01b, a hard cut. The ring closes,
// the shackle rises, the band flips to ACTIVE, and one second later Drive dissolves in.
void DriveSession::unlock() {
  give_up_at_us_ = 0; // whatever was being waited for, it happened
  warn_at_us_ = 0;    // and there is nothing to complain about
  exit_until_us_ = 0; // any older request to stop is stale
  exit_requested_ = false;
  exit_then_menu_ = false;
  host_.ring_open();
  set_locked(false);
}

// Stopped. Asked for, or done to us? Leaving on request needs no
// explanation; the MIB stopping the chair by itself does, and it has to be
// said on the screen the user lands on.
void DriveSession::chair_stopped(const MibView &mib) {
  const bool asked = exit_requested_;
  const bool then_menu = exit_then_menu_; // never without `asked`
  exit_until_us_ = 0;
  exit_requested_ = false;
  exit_then_menu_ = false;
  // Before set_locked: an instant screen change loads the Locked screen, and
  // runs the arrival on it, inside it.
  host_.open_menu_on_arrival(then_menu);
  set_locked(true);
  if (!asked && !mib_mode(mib)) {
    // The link going is not the MIB deciding anything: say which it was.
    // DRIVE_LOST reads the cause live ("RTPS LINK") and clears when
    // the MCB is back; DRIVE_STOPPED is the MIB's own decision. A MIB
    // mode needs neither: its own banner says why.
    host_.raise_banner(mib.connected ? Refusal::DRIVE_STOPPED : Refusal::DRIVE_LOST);
  }
}

// Unlocking starts the timer that opens Drive. Locking goes straight
// back to the Locked screen from wherever you were -- a hard cut, per the
// spec's rule that the move between LOCKED and ACTIVE is instant -- so a
// re-lock can never strand you on a screen that assumes the chair may move. The timer goes
// first: a re-lock inside its second would otherwise be undone by the advance it left running.
void DriveSession::set_locked(bool locked) {
  host_.cancel_drive_screen_timer();
  if (locked) {
    host_.ring_rest();
    host_.load_locked_screen();
  } else {
    host_.start_drive_screen_timer();
  }
  host_.set_locked(locked);
  update_stick_gate();
}

void DriveSession::update_stick_gate() {
  const bool menu_shut = !host_.menu_open();
  const Screen screen = host_.screen();
  const bool drives = !host_.locked() && screen == Screen::DRIVE && menu_shut;
  // The seat stick the same way, and only while the MIB would take manual seat
  // control (seat_ready: IDLE). Re-checked on every tick, so a MIB that
  // starts driving or faults cuts the seat stick within one tick.
  const bool seat = screen == Screen::SEAT_CONTROL && menu_shut && seat_ready(host_.mib());
  host_.set_stick_gate(drives, seat);
}

void DriveSession::ask(DriveRequest request) {
  request_.store(request);
  republish();
}

bool DriveSession::can_ask_to_drive() const {
  return host_.locked() && !host_.ring_waiting() && host_.screen() == Screen::LOCKED &&
         !host_.menu_open() && mcb_ready(host_.mib());
}

void DriveSession::ask_to_drive() {
  if (!host_.locked() || host_.ring_waiting()) {
    return; // already driving, or already asked
  }
  if (!mcb_ready(host_.mib())) {
    host_.ring_rest();
    host_.raise_banner(Refusal::DRIVE);
    host_.refusal_feedback();
    return;
  }
  // Before the request: from here the stick drives only once it has been let go.
  host_.wait_for_stick_centre();
  host_.ring_wait();
  // Ask, then wait: follow_mib opens the screen when the MIB says
  // it is driving, and the deadline is only how long to wait before giving up.
  const int64_t now = host_.now_us();
  ask(DriveRequest::ENABLE);
  warn_at_us_ = now + ANSWER_US;
  give_up_at_us_ = now + GIVE_UP_US;
}

void DriveSession::ask_to_stop(bool then_menu) {
  ask(DriveRequest::DISABLE);
  exit_requested_ = true;
  exit_then_menu_ = then_menu;
  exit_until_us_ = host_.now_us() + ANSWER_US;
}

bool DriveSession::menu_key_waits() {
  // While driving, the menu is the way off the Drive screen, and whether
  // driving stops is the MIB's call. So the key asks it to stop, and the menu
  // opens over the Locked screen once it has (chair_stopped). If
  // the MIB keeps driving, the Drive screen stays and its banner says so.
  if (host_.screen() == Screen::DRIVE && !host_.locked()) {
    if (exit_until_us_ == 0) {
      ask_to_stop(true);
    }
    return true;
  }
  // Push assist is the same: leaving its screen asks the MIB to end it, and the menu
  // opens once it has (push_assist_tick). If the MIB keeps it, the screen stays.
  if (mib_mode(host_.mib()) == MibSystemState::PUSH_ASSIST) {
    push_assist_exit_then_menu_ = true;
    push_assist_exit_sent_us_.store(0); // a key press is always sent
    exit_push_assist();
    return true;
  }
  return false;
}

bool DriveSession::home_refused() {
  // The push assist screen is left only through the MIB (menu_key_waits).
  if (mib_mode(host_.mib()) != MibSystemState::PUSH_ASSIST) {
    return false;
  }
  host_.refusal_feedback();
  return true;
}

// Push assist rides DriveCommand as push_assist on a DISABLE (rammp-rtps#18: a DISABLE
// with it set asks for PUSH_ASSIST, one without asks for IDLE). Neither request is kept
// in request_, so each goes out on its own. A re-sent request_ (a profile
// tap, tick's give-up) would be a plain DISABLE and would end push assist;
// what keeps that from happening is the screen, not the protocol: in PUSH_ASSIST the
// HMI sits on the Locked screen's banner (follow_mib), where neither
// path can be reached. The e-stop's DISABLE ending push assist is wanted.
void DriveSession::ask_for_push_assist() {
  host_.publish(DriveRequest::DISABLE, true);
  push_assist_until_us_ = host_.now_us() + ANSWER_US;
}

// Sent again every PUSH_ASSIST_EXIT_RESEND_US
// for as long as the input lasts, since the MIB answers only with its next status and
// the link is best-effort. The contract allows this (rammp-rtps#18): a request may be
// repeated until MibStatus answers it, and this one stops the moment the MIB has left.
// push_assist_tick sounds the refusal if the MIB is still in push assist
// ANSWER_US after the first request it has not answered.
void DriveSession::exit_push_assist() {
  const int64_t now = host_.now_us();
  if (now - push_assist_exit_sent_us_.load() < PUSH_ASSIST_EXIT_RESEND_US) {
    return;
  }
  push_assist_exit_sent_us_.store(now);
  int64_t none = 0;
  push_assist_exit_since_us_.compare_exchange_strong(none, now);
  host_.publish(DriveRequest::DISABLE, false);
}

// The Skunk Works tile's answer window, the exit's, and the inputs push assist refused. The
// state alone here, without the link: a MIB that went quiet in push assist is still in it.
void DriveSession::push_assist_tick() {
  const int64_t now = host_.now_us();
  const bool in_push_assist = host_.mib().state == MibSystemState::PUSH_ASSIST;
  if (refused_input_.exchange(false)) {
    host_.refusal_feedback();
  }
  if (push_assist_until_us_ != 0) {
    if (in_push_assist) {
      push_assist_until_us_ = 0; // granted: the mode's own banner is up
    } else if (now >= push_assist_until_us_) {
      push_assist_until_us_ = 0;
      host_.raise_banner(Refusal::PUSH_ASSIST);
    }
  }
  const int64_t since = push_assist_exit_since_us_.load();
  if (since == 0) {
    return;
  }
  if (!in_push_assist) {
    // Left. The burger key asked for the menu, over the Locked screen it is on.
    push_assist_exit_since_us_.store(0);
    if (push_assist_exit_then_menu_) {
      host_.open_menu_here();
    }
    push_assist_exit_then_menu_ = false;
  } else if (now - since >= ANSWER_US) {
    // Refused: the screen stays, and says so the way any refused press does.
    push_assist_exit_since_us_.store(0);
    push_assist_exit_then_menu_ = false;
    host_.refusal_feedback();
  }
}

} // namespace hmi::drive
