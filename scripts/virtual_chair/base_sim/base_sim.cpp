// base_sim(.exe): the real joystick's virtual chair (virtual_chair.py) moves the base with the base
// firmware's OWN pose code (base_rig.hpp: BaseController + PoseRunner from prototype-fw base_linkage
// on simulated actuators, real time). So a pose move in the 3D is the move the chair makes: the same
// stages in the same order (HOLO <-> FWD: the middles lift and lower straight, wheels coming down
// first so four stay on the ground; FWD <-> HOME through HOLO; heights level), the same refusals,
// the same re-plan after a stop part way.
//
// virtual_chair.py starts this program and talks to it over stdin / stdout:
//   in:  one command per line (base_rig.hpp), or "quit"
//   out: a status JSON line every 100 ms (base_rig.hpp); lines starting with '#' are the log
// virtual_joystick.html runs the same rig compiled to WebAssembly (base_sim_web.cpp).
//
// Build: build.sh (Linux, and base_sim.exe for Windows with mingw-w64). Needs prototype-fw.
#include <atomic>
#include <chrono>
#include <cstdio>
#include <deque>
#include <iostream>
#include <mutex>
#include <string>
#include <thread>

#include "base_rig.hpp"

using namespace std::chrono_literals;

namespace {
std::mutex out_mutex;
void out(const std::string &line) {
  std::lock_guard l(out_mutex);
  std::fwrite(line.data(), 1, line.size(), stdout);
  std::fputc('\n', stdout);
  std::fflush(stdout);
}
base_rig::Rig rig; // static: the motors are referenced by the controller
} // namespace

int main() {
  if (!rig.init([](const std::string &s) { out("#" + s); }))
    return 1;

  std::atomic<bool> quit{false};
  std::mutex in_mutex;
  std::deque<std::string> lines;
  std::thread reader([&] {
    std::string line;
    while (std::getline(std::cin, line)) {
      if (!line.empty() && line.back() == '\r') line.pop_back();
      std::lock_guard l(in_mutex);
      lines.push_back(line);
    }
    quit = true; // the script has gone: so does this
  });
  reader.detach();

  std::atomic<bool> planned{false};
  std::thread planner([&] { // the stored routes, as the board does after boot (0.1 s here)
    rig.precompute();
    planned = true;
  });

  auto next_out = std::chrono::steady_clock::now();
  while (!quit) {
    std::deque<std::string> todo;
    {
      std::lock_guard l(in_mutex);
      todo.swap(lines);
    }
    for (const auto &line : todo) {
      if (line == "quit") quit = true;
      else rig.command(line);
    }
    if (planned) rig.tick(); // the board's pose task: precompute first, then tick
    else rig.c->watchdog_tick();
    const auto now = std::chrono::steady_clock::now();
    if (now >= next_out) {
      next_out = now + 100ms;
      out(rig.status_json());
    }
    std::this_thread::sleep_for(50ms); // 20 Hz, as the board's pose and watchdog tasks
  }
  if (planner.joinable()) {
    if (planned) planner.join();
    else planner.detach(); // quitting during the plan: the process ends anyway
  }
  return 0;
}
