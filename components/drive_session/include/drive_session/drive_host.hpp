#pragma once
// hmi::drive::DriveHost: what DriveSession asks of the rest of the firmware.

#include <cstdint>

#include "drive_session/mib_view.hpp"

namespace hmi::drive {

/// The screen that is up, as far as driving cares.
enum class Screen : uint8_t { LOCKED, DRIVE, SEAT, SEAT_CONTROL, OTHER };

/// Why the user is told no, or that driving ended (the banners of hmi_ui's RefusalView).
enum class Refusal : uint8_t {
  DRIVE,             ///< asked to drive, and the MCB is not ready
  DRIVE_NOT_GRANTED, ///< asked to drive, never got ENABLED
  DRIVE_STOPPED,     ///< was driving, the MIB stopped it
  DRIVE_LOST,        ///< was driving, then the link went
  EXIT,              ///< asked to stop, the MIB is still driving
  SEAT,              ///< on a seat screen, and the MCB is no longer ready
  PUSH_ASSIST,       ///< asked for push assist, never got it
};

/// The rest of the firmware, as DriveSession sees it. Every call comes from the LVGL task with
/// its lock held, except now_us() and publish(), which may also come from the stick task.
class DriveHost {
public:
  /// The time, microseconds since boot.
  virtual int64_t now_us() = 0;
  /// What is known of the MIB right now.
  virtual MibView mib() = 0;
  virtual Screen screen() = 0;
  virtual bool menu_open() = 0;
  /// Whether the HMI shows LOCKED (not driving) rather than ACTIVE.
  virtual bool locked() = 0;
  /// Whether the padlock's ring is going round, waiting for the MIB's answer.
  virtual bool ring_waiting() = 0;

  /// One DriveCommand, with the drive profile that is set.
  virtual void publish(rammp::DriveRequest request, bool push_assist) = 0;
  /// From now on the stick drives only once it has been back in its dead zone.
  virtual void wait_for_stick_centre() = 0;
  /// Whether the stick drives, and whether it moves the seat.
  virtual void set_stick_gate(bool drives, bool moves_seat) = 0;

  virtual void ring_rest() = 0; ///< the ring empty and still
  virtual void ring_wait() = 0; ///< a quarter of it going round
  virtual void ring_open() = 0; ///< closed, with the shackle up and a click felt
  virtual void set_locked(bool locked) = 0;
  virtual void load_locked_screen() = 0; ///< at once, from wherever the user is
  virtual void start_drive_screen_timer() = 0;
  virtual void cancel_drive_screen_timer() = 0; ///< nothing if none is running

  virtual void go_home() = 0;
  virtual void open_menu_on_arrival(bool open) = 0; ///< on the next screen to load
  virtual void open_menu_here() = 0;

  virtual void raise_banner(Refusal why) = 0; ///< the banner
  virtual void refusal_feedback() = 0;        ///< the sound and the buzz

protected:
  constexpr DriveHost() = default;
  ~DriveHost() = default;
};

} // namespace hmi::drive
