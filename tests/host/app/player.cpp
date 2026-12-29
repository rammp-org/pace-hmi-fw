// Runs the firmware's app_main on the PC and plays a script to it.
//
//   app --script FILE --trace FILE [--shots DIR] [--jitter SEED]
//
// A script line is "<ms since the start> <command> [arguments]", in time order; # is a comment.
//   touch X Y | release | stick H V T | adc 0|1 | button 0|1 | light 0|1 | gpio PIN LEVEL
//   shot NAME | end | and the simulated MIB's (net.cpp)
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <thread>
#include <unistd.h>

#include "board.hpp"
#include "m5stack-tab5.hpp"
#include "sched.hpp"
#include "trace.hpp"

extern "C" void app_main(void);

namespace {

std::string shots;

void run(const std::string &name, const std::string &rest) {
  std::istringstream in(rest);
  if (name == "touch") {
    int x = 0;
    int y = 0;
    in >> x >> y;
    board::touch(x, y);
  } else if (name == "release") {
    board::touch_release();
  } else if (name == "stick") {
    board::Stick &s = board::stick();
    in >> s.horizontal >> s.vertical >> s.twist;
  } else if (name == "adc") {
    int works = 1;
    in >> works;
    board::stick().read_fails = works == 0;
  } else if (name == "button") {
    int down = 0;
    in >> down;
    board::press_side_button(down != 0);
  } else if (name == "light") { // the Tab5's own button: the next brightness
    int down = 0;
    in >> down;
    espp::M5StackTab5::get().button_from_script(down != 0);
  } else if (name == "gpio") {
    int pin = 0;
    int level = 1;
    in >> pin >> level;
    board::set_gpio(pin, level);
  } else if (name == "shot") {
    std::string shot;
    in >> shot;
    trace::event("SHOT", "{} {} {:016x}", shot, board::screen_name(), board::frame_hash());
    if (!shots.empty()) {
      board::save_frame(shots + "/" + shot + ".ppm");
    }
  } else if (name == "end") {
    trace::event("END", "{}", board::screen_name());
    trace::finish();
  } else if (!net::command(name, rest)) {
    std::fprintf(stderr, "unknown command: %s %s\n", name.c_str(), rest.c_str());
    _exit(2);
  }
}

void play(std::ifstream script) {
  sched::set_priority(22);
  std::string line;
  while (std::getline(script, line)) {
    if (line.empty() || line[0] == '#') {
      continue;
    }
    std::istringstream in(line);
    int64_t ms = 0;
    std::string name;
    std::string rest;
    in >> ms >> name;
    std::getline(in, rest);
    if (const int64_t wait = ms * 1000 - sched::now_us(); wait > 0) {
      sched::sleep_us(wait);
    }
    trace::event("DO", "{}{}", name, rest);
    run(name, rest);
  }
  std::fprintf(stderr, "the script has no end line\n");
  _exit(2);
}

} // namespace

int main(int argc, char **argv) {
  std::string script;
  for (int i = 1; i + 1 < argc; i += 2) {
    const std::string key = argv[i];
    if (key == "--script") {
      script = argv[i + 1];
    } else if (key == "--trace") {
      trace::open(argv[i + 1]);
    } else if (key == "--shots") {
      shots = argv[i + 1];
    } else if (key == "--jitter") {
      sched::set_jitter(std::strtoull(argv[i + 1], nullptr, 10));
    }
  }
  std::ifstream file(script);
  if (!file) {
    std::fprintf(stderr, "usage: app --script FILE --trace FILE [--shots DIR] [--jitter SEED]\n");
    return 2;
  }
  std::thread(play, std::move(file)).detach();
  app_main();
  return 1; // app_main returns only when start-up failed
}
