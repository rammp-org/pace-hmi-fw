// base_sim.wasm: base_rig.hpp (the base firmware's own pose code on simulated actuators) for
// virtual_joystick.html, which runs the whole virtual chair in the page with no script. The page's
// worker calls these every 50 ms; time is the browser's (WASI clock_time_get).
//
//   bs_init()        build the rig at HOME and work out the stored routes (~0.5 s); 0 = failed
//   bs_buf()         a 4 KiB buffer: a command line in, the status JSON / a log line out
//   bs_cmd()         run the command line in bs_buf() (base_rig.hpp: pose / stop / block)
//   bs_tick()        the board's 20 Hz pose + watchdog tick
//   bs_status()      the status JSON into bs_buf(); its length
//   bs_log()         the next log line into bs_buf(); its length, 0 = none
//
// Build: build_web.sh (clang wasm32-wasi; no threads: wasm_no_threads.hpp).
#include <cstring>
#include <deque>
#include <string>

#include "base_rig.hpp"

#define WASM_EXPORT(name) extern "C" __attribute__((export_name(#name)))

namespace {
base_rig::Rig rig;
char buf[4096];
std::deque<std::string> logs;
int put(const std::string &s) {
  const size_t n = std::min(s.size(), sizeof(buf) - 1);
  std::memcpy(buf, s.data(), n);
  buf[n] = 0;
  return static_cast<int>(n);
}
} // namespace

WASM_EXPORT(bs_buf) char *bs_buf() { return buf; }

WASM_EXPORT(bs_init) int bs_init() {
  if (!rig.init([](const std::string &s) {
        if (logs.size() < 200) logs.push_back(s);
      }))
    return 0;
  rig.precompute();
  return 1;
}

WASM_EXPORT(bs_cmd) void bs_cmd() { rig.command(buf); }
WASM_EXPORT(bs_tick) void bs_tick() { rig.tick(); }
WASM_EXPORT(bs_status) int bs_status() { return put(rig.status_json()); }
WASM_EXPORT(bs_log) int bs_log() {
  if (logs.empty()) return 0;
  const int n = put(logs.front());
  logs.pop_front();
  return n;
}
