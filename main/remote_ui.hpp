#pragma once

/**
 * @file remote_ui.hpp
 * @brief A debug channel that lets a PC see the panel and drive it.
 *
 * Without this the only feedback from the HMI is a person looking at it, which
 * is no way to check twelve screens, seven menu rows and two themes. This opens
 * a TCP server that hands out the current frame and injects touch, joystick and
 * button input, so the whole UI can be walked and captured from a script
 * (scripts/hmi_ui.py).
 *
 * Line-oriented ASCII in, one line of ASCII back -- except SHOT, which answers
 * with a `FRAME <w> <h> <bytes>` line and then that many bytes of raw RGB565.
 *
 *   SHOT [2]                  the active screen; "2" halves each axis
 *   TAP x y                   press, hold kTapMs, release
 *   PRESS x y / RELEASE       a held touch, for a drag
 *   SWIPE x0 y0 x1 y1 ms      interpolated between the two
 *   KEY UP|DOWN|LEFT|RIGHT    the joystick, HELD until KEY NONE
 *   KEY NONE                  let the stick go
 *   KEY ENTER                 one press of the stick button (select)
 *   BTN 0|1                   the GPIO48 button, held
 *   THEME 0|1                 night / day
 *   STICK h v t               raw stick mV (horizontal, vertical, twist) in place of the
 *                             ADC's, for kStickInjectMs; send it again to hold it. Only in
 *                             a CONFIG_HMI_BENCH_STICK_INJECT build
 *   STICK OFF                 the real stick again
 *   SCREEN                    the active screen's name
 *   FOCUS                     where input stands: the joystick's focused object
 *                             (x,y,size,state) and each pointer's state
 *   PING                      OK, for a liveness check
 *
 * One client at a time: a second connection is accepted and closed, so a
 * half-dead session cannot lock the channel out.
 *
 * What it can and cannot reach. The joystick directions it injects go into the
 * keypad latch LVGL reads, never into the stick values sent to the MCB, so it
 * cannot steer the chair (STICK can: that is why it has a Kconfig option of its own).
 * It CAN press anything on screen and hold the stick
 * button (BTN): asking the MIB to drive, the seat and actuator jog buttons, the
 * drive mode. Those move things. There is no
 * authentication, so anything on the network can do it -- which is why the
 * channel is compiled out unless CONFIG_HMI_REMOTE_UI is set, and must stay out
 * of anything that leaves the bench.
 */

#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>

#include "sdkconfig.h"

/// The port the server listens on. Well clear of RTPS's 7400-7411.
inline constexpr uint16_t kRemoteUiPort = 3333;

/// How long one STICK line holds: a client that dies lets go of the stick.
inline constexpr int kStickInjectMs = 300;

/// Raw stick millivolts, as the ADC reads them.
struct StickMv {
  float horizontal = 0.0f;
  float vertical = 0.0f;
  float twist = 0.0f;
};

#if CONFIG_HMI_BENCH_STICK_INJECT
inline constexpr bool kBenchStickInject = true;
#else
inline constexpr bool kBenchStickInject = false;
#endif

/// The stick the bench injects, or empty: none sent, let go, or older than kStickInjectMs.
std::optional<StickMv> remote_ui_stick();

struct RemoteUiConfig {
  /// The lock every LVGL call outside the LVGL task has to hold.
  std::recursive_mutex *lvgl_mutex = nullptr;
  /// The held joystick direction, as an LV_KEY_* value; 0 = let go. Writes the
  /// same latch the ADC task writes, so what gets tested is the real handling.
  std::function<void(uint32_t)> set_key;
  /// One press of the stick button (the ENTER the keypad indev consumes).
  std::function<void()> press_select;
  /// The GPIO48 test button, held.
  std::function<void(bool)> set_button;
  /// The active screen's name, for SCREEN. Called under the LVGL lock.
  std::function<const char *()> screen_name;
};

/// Start the server task. Call once from app_main, after ui_init and the LVGL
/// task, and after the network is up. A no-op when CONFIG_HMI_REMOTE_UI is off.
void remote_ui_start(const RemoteUiConfig &config);
