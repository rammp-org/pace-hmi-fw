#pragma once

// W5500 SPI Ethernet + the HMI's RTPS participant. Messages: messages/joystick_message.hpp
// (the shared rammp-rtps spec) plus this HMI's hmi_rtps_spec.hpp.

#include <cstdint>
#include <functional>
#include <span>
#include <string>

#include "base_message.hpp" // Lift Drive base poses: local draft, not yet in rammp-rtps
#include "hmi_rtps_spec.hpp"

/// The link to the MCB, worst to best (the TopBar RTPS indicator colours).
enum class RtpsLinkState {
  ETH_FAILED, ///< W5500 bring-up failed at boot
  LINK_DOWN,  ///< no Ethernet link
  NO_IP,      ///< link up, no DHCP lease
  NO_PEER,    ///< no MibStatus within rammp::kMibStatusTimeout (or never)
  CONNECTED,  ///< McbStatus arriving
};
RtpsLinkState rtps_comms_link_state();                          ///< any task
const char *rtps_comms_link_state_name(RtpsLinkState state);    ///< "NO_PEER"
std::string rtps_comms_link_state_meaning(RtpsLinkState state); ///< the likely cause

// Handlers: register before rtps_comms_start(). They run on the RTPS receive task,
// so they reach the UI only through subjects, under lvgl_mutex.
void rtps_comms_on_brightness(std::function<void(float percent)> handler);
/// The MIB's whole state: what the chair is doing, where the seat is, the clock.
void rtps_comms_on_mib_status(std::function<void(const rammp::MibStatus &)> handler);
void rtps_comms_on_diagnostics(std::function<void(const rammp::Diagnostics &)> handler);
/// The motor debug list: every motor the MIB commands, with its latest state.
void rtps_comms_on_motors(std::function<void(const rammp::Motors &)> handler);
/// The Lift Drive base's pose state (base_message.hpp): where it is, what a press may start.
void rtps_comms_on_base_status(std::function<void(const rammp::BaseStatus &)> handler);
/// ProtoBOB (base_message.hpp Rev C): where the seat and swivel are, the last seat move.
void rtps_comms_on_seat_move_status(std::function<void(const rammp::SeatMoveStatus &)> handler);
void rtps_comms_on_selftest_run(std::function<void(uint8_t run_id)> handler);
/// `peer_rx`: the peer's count of pings received; -1 when the pong was a plain echo.
void rtps_comms_on_selftest_pong(std::function<void(uint16_t seq, int peer_rx)> handler);

// Publishers: any task. They return false, quietly, until the participant is up
// and a peer has matched. While hmi_estop.is_active(): the stick goes out centred, a drive
// ENABLE goes out as DISABLE (and one DISABLE goes out the moment the stop engages,
// from the stick's task), and seat requests and seat sticks are not sent.
bool rtps_comms_publish_adc(float x, float y, float twist, rammp::Buttons buttons);
/// Which topic SeatControlScreen sends the stick on.
enum class SeatStick : uint8_t {
  NONE,   ///< not on SeatControlScreen: nothing to send
  SEAT,   ///< rammp::kJoystickSeatXYTwist
  SWIVEL, ///< rammp::kJoystickSwivelXYTwist
};
/// The stick on the seat or the swivel topic, the same XYTwist as driving. NONE sends nothing.
bool rtps_comms_publish_seat_stick(SeatStick target, float x, float y, float twist,
                                   rammp::Buttons buttons);
/// Ask the MIB for a drive state, with the profile to drive with. push_assist with
/// DISABLE asks for PUSH_ASSIST (the handle drives) instead of IDLE; every caller says.
bool rtps_comms_publish_drive(rammp::DriveRequest request, rammp::DriveProfile profile,
                              bool push_assist);
/// Ask the MIB to put one seat axis at `target` (absolute, in the axis' whole units).
bool rtps_comms_publish_seat(rammp::SeatAxis axis, float target);
/// Ask the MIB to jog one motor (hold-to-run: resend while held, 0 = stop). Not sent
/// while the e-stop is active.
bool rtps_comms_publish_motor_jog(uint8_t axis_id, int8_t direction);
/// Ask the base for a pose (base_message.hpp): hold-to-run, resend at least every 100 ms
/// while held; NONE = stop now. `seq` +1 per press. Not sent while the e-stop is active.
bool rtps_comms_publish_base_pose(rammp::BasePose pose, uint8_t height_in, uint8_t seq);
/// ProtoBOB (Rev C): release / engage the brakes. One-shot per seq (the caller repeats it).
/// ENGAGE_BRAKES is sent even while the e-stop is active (it only ever stops things).
bool rtps_comms_publish_base_command(rammp::BaseAction action, uint8_t seq);
/// ProtoBOB (Rev C): the seat to a point / the swivel to an angle. Hold-to-run like the base
/// pose; STOP = stop now. Not sent while the e-stop is active (except STOP).
bool rtps_comms_publish_seat_move(const rammp::SeatMoveCommand &cmd);
bool rtps_comms_publish_selftest_ping(uint16_t seq);

bool rtps_comms_publish_selftest_report(const rammp::SelfTestReport &report);

/// Diagnostics arrivals, for the DiagnosticsScreen. Any task.
struct RtpsDiagStats {
  int64_t last_us = 0;        ///< esp_timer time of the latest sample; 0 = never
  int32_t rate_tenths_hz = 0; ///< over the last 4 s; 0 with fewer than 2 samples
};
RtpsDiagStats rtps_comms_diag_stats();

/// MibStatus arrivals since the last reset, for the self test.
struct RtpsMcbStats {
  uint32_t samples = 0;   ///< samples decoded
  uint32_t lost = 0;      ///< gaps in `seq`
  int64_t first_us = 0;   ///< esp_timer time of the first sample
  int64_t last_us = 0;    ///< esp_timer time of the latest sample
  int64_t max_gap_us = 0; ///< longest time between two samples
};
void rtps_comms_mcb_stats_reset();
RtpsMcbStats rtps_comms_mcb_stats();

/// Brings up Ethernet, then starts RTPS in the background once DHCP gives an IP
/// (no timeout, so a cable plugged in later works). False = no W5500; the HMI runs on.
bool rtps_comms_start();
