#pragma once
// hmi::drive::DriveSession: locked, asking the MIB to drive, driving, asking it to stop, and push
// assist. The MIB decides whether the chair drives; this decides when the HMI asks, what it shows
// for the answer, and when the stick may drive.
//
// Moved from v6.1.0-alpha's main.cpp (drive_screen_follow_state, drive_wait_poll and the
// functions round them) without a change of behaviour: components/drive_session/test runs that
// code, copied verbatim, beside this one.

#include <atomic>
#include <chrono>
#include <cstdint>

#include "drive_session/drive_host.hpp"

namespace hmi::drive {

/// The MIB decides whether the chair drives: the joystick asks with a DriveCommand and
/// shows the DriveScreen only once MibStatus says ENABLED. Two windows, because saying
/// "that was refused" and giving up on the request are different jobs.
///
/// ANSWER_US is when to speak. One MibStatus period plus a margin, so a sample
/// already in flight when the request went out cannot be mistaken for a refusal.
/// This is as early as a refusal can honestly be known, and waiting longer just
/// reads as the HMI ignoring the user.
inline constexpr int64_t ANSWER_US = std::chrono::duration_cast<std::chrono::microseconds>(
                                         rammp::kMibStatusPeriod + std::chrono::milliseconds{250})
                                         .count();
/// GIVE_UP_US is when to stop asking, so a silent MIB is not left with a live
/// request. The warning is long since up by then.
inline constexpr int64_t GIVE_UP_US =
    std::chrono::duration_cast<std::chrono::microseconds>(rammp::kMibStatusTimeout).count();
/// How often a request to end push assist goes out again while its input lasts.
inline constexpr int64_t PUSH_ASSIST_EXIT_RESEND_US = 500 * 1000;

/// One instance. Every call on the LVGL task with its lock held, except exit_push_assist(),
/// refuse_input() and republish(), which may come from any task.
///
/// Locked means "not driving", and the Locked screen is where that changes. Holding the stick
/// forward, or its button (UI Settings "Start driving"), asks the MIB to start driving, and
/// nothing unlocks until the MIB says it has. The ring round the padlock shows where that
/// stands: it fills while the hold lasts, a quarter of it goes round while the MIB is asked, and
/// it closes when the MIB answers. Then the spec's 01b frame -- the shackle rises, the band
/// flips to ACTIVE -- held one second, and Drive dissolves in.
///
/// Locking again is the MIB's call too: the chair stops, asked (the drive-exit
/// hold) or not (a fault, the link), and tick() brings the Locked screen back with the reason on
/// its banner.
class DriveSession {
public:
  /// @param host must outlive this
  explicit constexpr DriveSession(DriveHost &host)
      : host_(host) {}

  /// Every 250 ms: follows the MIB, and says so when a request got no answer.
  void tick();

  /// Whether the Locked screen's hold applies: only while there is something to ask. A MIB that
  /// is not ready gets the refusal once the push is a hold instead (RefusalView::poll), rather
  /// than a ring that fills for a second and then says no.
  [[nodiscard]] bool can_ask_to_drive() const;

  /// The unlock hold completed. Refused on the spot when the MIB could not act on it; otherwise
  /// asked, with the ring going round until the MIB answers.
  void ask_to_drive();

  /// Asks the MIB to stop driving: the exit hold, or the burger key on the Drive screen, which
  /// may open the menu only once driving has stopped (`then_menu`). Ask only: tick() leaves the
  /// screen when the MIB does stop, and says so if it does not, so a MIB that does not stop
  /// cannot leave someone looking at the main screen while the chair is still moving.
  void ask_to_stop(bool then_menu);

  /// The burger key with the menu shut: true if it has to wait for the MIB, which has been asked.
  [[nodiscard]] bool menu_key_waits();

  /// The band's DRIVE cell: true if going home is refused.
  [[nodiscard]] bool home_refused();

  /// Asks for push assist (the Skunk Works tile). The Locked screen says it was refused if the
  /// MIB never enters it.
  void ask_for_push_assist();

  /// Asks the MIB to end push assist: the "Start driving" input while in PUSH_ASSIST (the stick
  /// task calls this every cycle of it), or the burger key. Any task.
  void exit_push_assist();

  /// The input that does not end push assist was used: tick() makes the refusal felt. Any task.
  void refuse_input() { refused_input_.store(true); }

  /// Sends the request again as it is, for a drive profile that changed. Any task.
  void republish() { host_.publish(request_.load(), false); }

  /// Only the stick may drive, and only on the Drive screen with the menu shut: everywhere else
  /// the same stick is walking focus around, and a push meant for the next row must not also
  /// move the chair. Called on every change of screen, menu or lock.
  void update_stick_gate();

private:
  void follow_mib();
  void unlock();
  void chair_stopped(const MibView &mib);
  void set_locked(bool locked);
  void ask(rammp::DriveRequest request);
  void push_assist_tick();

  DriveHost &host_;

  std::atomic<rammp::DriveRequest> request_{rammp::DriveRequest::DISABLE};
  int64_t give_up_at_us_ = 0; // 0 = not waiting for an answer
  int64_t warn_at_us_ = 0;    // 0 = nothing left to say about that request
  // Leaving is a request too: the MIB decides when driving stops, so the exit gesture
  // asks and this is how long to wait before telling the user it was refused.
  int64_t exit_until_us_ = 0; // 0 = not waiting for the MIB to stop
  // Latched separately from the deadline: a refused exit clears the deadline when it
  // raises its warning, and the MIB granting the stop late must still read as the user
  // leaving rather than as the chair stopping on its own.
  bool exit_requested_ = false;
  // The stop was asked by the burger key, not the exit hold: once the MIB grants
  // it, the menu opens over the Locked screen, which is what the key was for.
  bool exit_then_menu_ = false;

  int64_t push_assist_until_us_ = 0; // 0 = not waiting for an answer
  std::atomic<int64_t> push_assist_exit_sent_us_{0};
  std::atomic<int64_t> push_assist_exit_since_us_{0}; // 0 = nothing unanswered
  // The burger key asked: once the MIB has left, the menu opens over the Locked
  // screen, which is what the key was for.
  bool push_assist_exit_then_menu_ = false;
  std::atomic<bool> refused_input_{false};
};

} // namespace hmi::drive
