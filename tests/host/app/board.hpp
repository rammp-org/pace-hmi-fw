// The board as the script sees it: what the inputs read, and what the firmware did to it.
#pragma once

#include <cstdint>
#include <string>

namespace board {

inline constexpr int WIDTH = 720;
inline constexpr int HEIGHT = 1280;

struct Stick {
  float horizontal = 1493.0f; // mV, as the ADC reads them
  float vertical = 1505.0f;
  float twist = 1494.0f;
  bool read_fails = false;
};
Stick &stick();

void touch(int x, int y);
void touch_release();
void set_gpio(int pin, int value); ///< runs the pin's interrupt, as an edge does
int gpio(int pin);
void press_side_button(bool down);

/// Hash of the frame on the panel, and of the frame below the top bar.
uint64_t frame_hash();
bool save_frame(const std::string &path); ///< as a PPM picture

/// The remote UI's hooks, from remote_ui_start: the active screen's name.
const char *screen_name();
std::string storage_dir();
} // namespace board

namespace net {
/// One script line for the simulated MIB and the link. False = not one of its commands.
bool command(const std::string &name, const std::string &rest);
} // namespace net
