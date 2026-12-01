#pragma once

// When to rebuild RTPS because the MIB has gone quiet while it still looks
// present. The joystick's port of the drive boards' backstop (pace-racer-fw#29,
// its D47).
//
// On the ESP32s espp derives the participant GUID prefix from the Ethernet MAC,
// so a MIB that reboots comes back with the SAME GUID and its sequence numbers
// restart at 1. If it is back before the HMI's lease on it has run out, the HMI
// keeps the old proxies, the MIB's new announcements keep them alive, and the
// best-effort readers drop every new sample as older than one already seen
// (espp StatelessReader: sn < expectedSN). MibStatus, the e-stop and the rest
// stop arriving for about as long as the MIB had been up before, which after
// hours looks permanent. A fresh participant has no proxies. It has to stay
// down for Policy::down_ms first, so the MIB forgets this HMI too (the HMI's
// GUID does not change either) and both sides discover each other from scratch.
//
// Here the rebuild is a restart of the HMI: the e-stop node keeps a pointer to
// the participant and cannot be detached, which is also why a changed lease
// restarts the HMI (rtps_comms.cpp). Watch's backoff and count survive that
// restart through Carry.
//
// Pure: time and observations in, a decision out. rtps_comms steps it every
// 250 ms and does the restart; nothing here touches the network.
// Host-tested in test/link_watch/test_link_watch.cpp.
//
// Rules:
//  - The silence clock runs only while the participant is up and the MIB's
//    MibStatus writer is matched. Matched with no samples is the stuck state:
//    a MIB that is really gone drops out of the match once its lease runs out,
//    and then needs no rebuild, because it is discovered from scratch when it
//    comes back. So a HMI on a bench with no MIB never restarts.
//  - The clock restarts on every MibStatus, when the participant comes up, and
//    when the MIB's writer is matched again.
//  - First rebuild after first_ms of silence following a MibStatus. A
//    participant that has heard nothing since it came up, or since the match,
//    gets at least grace_ms, so a discovery in progress is never cut short.
//  - Each rebuild doubles the wait, up to max_ms; a MibStatus resets it.
//  - Never while this HMI's e-stop is engaged: the MIB forgets a source that
//    has been silent past the e-stop timeout and could then clear a stop the
//    switch still asks for.
//  - Never while the HMI commanded motion in the last still_ms: the MIB keeps
//    the last stick it received, with no timeout of its own, so the HMI goes
//    quiet only on a centred stick and no jog.
//  - Never while the caller is busy (a WiFi scan or join holds the radio).

#include <algorithm>
#include <cstdint>

namespace linkwatch {

struct Policy {
  /// Silence after the last MibStatus before the first rebuild. Past a MIB
  /// reboot (~5 s), so the first try is not spent while the MIB is still
  /// booting (the drive boards' 3 s first try was, about once per reboot).
  uint32_t first_ms{8000};
  /// Least silence when nothing has been heard since the participant came up
  /// or the MIB was matched again.
  uint32_t grace_ms{10000};
  /// Backoff ceiling.
  uint32_t max_ms{60000};
  /// RTPS held down per rebuild: longer than the MIB's lease on this HMI (5 s)
  /// plus its liveliness sweep (every 6 s), so it forgets the HMI too (11 s
  /// worst case; the drive boards' host reproduction recovered with holds of 8
  /// to 15 s, and failed with 6 s or none).
  uint32_t down_ms{15000};
  /// The stick centred and no jog for this long before RTPS may go quiet.
  uint32_t still_ms{1000};
};

enum class Decision : uint8_t {
  WAIT,        ///< nothing to do
  REBUILD,     ///< restart now; RTPS comes back after hold_remaining_ms()
  HELD_ESTOP,  ///< due, but this HMI's e-stop is engaged
  HELD_MOTION, ///< due, but a stick or a jog was sent within still_ms
  HELD_BUSY,   ///< due, but the caller is busy (WiFi scan or join)
};

struct Input {
  uint32_t now_ms{0};        ///< monotonic, wraps
  uint32_t rx{0};            ///< MibStatus samples received so far
  bool up{false};            ///< the participant is running
  bool matched{false};       ///< the MIB's MibStatus writer is matched to our reader
  uint32_t still_ms{0};      ///< how long since the last non-centred stick or jog went out
  bool estop_engaged{false}; ///< this HMI asks for the stop (estop::NodeStatus::engaged)
  bool busy{false};          ///< a WiFi scan or join holds the radio
};

/// What survives the restart a REBUILD becomes.
struct Carry {
  uint32_t wait_ms{0};  ///< the backoff in force; 0 = Policy::first_ms
  uint32_t rebuilds{0}; ///< rebuilds since power-on
};

/// How much longer RTPS stays down after a rebuild's restart. `uptime_ms` is
/// time since this boot; the HMI was already down for the restart itself, so
/// counting from boot is the conservative side.
inline uint32_t hold_remaining_ms(const Policy &p, uint32_t uptime_ms) {
  return uptime_ms >= p.down_ms ? 0 : p.down_ms - uptime_ms;
}

class Watch {
public:
  explicit Watch(Policy p = {}, Carry c = {})
      : p_(p)
      , wait_ms_(c.wait_ms != 0 ? std::min(c.wait_ms, p.max_ms) : p.first_ms)
      , rebuilds_(c.rebuilds) {}

  Decision step(const Input &in) {
    if (!seeded_) {
      seeded_ = true;
      last_rx_ = in.rx;
      since_ms_ = in.now_ms;
    }
    if (in.rx != last_rx_) {
      last_rx_ = in.rx;
      since_ms_ = in.now_ms;
      heard_ = true;
      wait_ms_ = p_.first_ms;
      return Decision::WAIT;
    }
    if (!in.up || !in.matched) {
      was_counting_ = false;
      since_ms_ = in.now_ms;
      return Decision::WAIT;
    }
    if (!was_counting_) {
      // Up, or matched again: a discovery is under way, and gets the grace
      // until its first MibStatus.
      was_counting_ = true;
      since_ms_ = in.now_ms;
      heard_ = false;
    }
    if (in.now_ms - since_ms_ < threshold_ms())
      return Decision::WAIT;
    if (in.estop_engaged)
      return Decision::HELD_ESTOP;
    if (in.still_ms < p_.still_ms)
      return Decision::HELD_MOTION;
    if (in.busy)
      return Decision::HELD_BUSY;
    rebuilds_++;
    wait_ms_ = wait_ms_ >= p_.max_ms / 2 ? p_.max_ms : wait_ms_ * 2;
    since_ms_ = in.now_ms;
    return Decision::REBUILD;
  }

  /// Silence that makes the next rebuild due (backoff, or the discovery grace).
  uint32_t threshold_ms() const { return heard_ ? wait_ms_ : std::max(wait_ms_, p_.grace_ms); }
  /// How long the MIB has been matched and silent (0 while not counting).
  uint32_t silence_ms(uint32_t now_ms) const { return was_counting_ ? now_ms - since_ms_ : 0; }
  uint32_t rebuilds() const { return rebuilds_; }
  /// What to keep across the restart after a REBUILD (the doubled wait).
  Carry carry() const { return {wait_ms_, rebuilds_}; }
  const Policy &policy() const { return p_; }

private:
  Policy p_;
  uint32_t wait_ms_;
  uint32_t rebuilds_;
  uint32_t last_rx_{0};
  uint32_t since_ms_{0};
  bool seeded_{false};
  bool was_counting_{false}; ///< up and matched at the last step
  bool heard_{false};        ///< a MibStatus since the clock last started
};

} // namespace linkwatch
