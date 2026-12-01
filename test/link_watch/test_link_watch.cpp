// Host test for the RTPS rebuild backstop (main/link_watch.hpp): the silence
// threshold, the discovery grace, the match gate, backoff growth and reset across
// the restart a rebuild is, the hold, and that it never acts while the e-stop is
// engaged, the stick or a jog is live, or the radio is busy.

#include <cstdio>
#include <vector>

#include "link_watch.hpp"

static int g_fail = 0;
#define CHECK(cond)                                                                                \
  do {                                                                                             \
    if (!(cond)) {                                                                                 \
      std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                                  \
      g_fail++;                                                                                    \
    }                                                                                              \
  } while (0)

using linkwatch::Carry;
using linkwatch::Decision;
using linkwatch::Input;
using linkwatch::Policy;
using linkwatch::Watch;

namespace {

constexpr uint32_t kTick = 250;      // rtps_comms steps the watch every 250 ms
constexpr uint32_t kBoot = 1000;     // restart to app start (the uptime clock's 0): a guess
constexpr uint32_t kDiscover = 1000; // participant up to the MIB's writer matched
constexpr uint32_t kForever = 0xFFFFFFFFu;

// The HMI as rtps_comms runs it, against a model MIB. Times: `wall` is the bench
// clock; the watch sees uptime, which restarts at every rebuild, as esp_timer does.
// A rebuild restarts the HMI with the watch's Carry, and RTPS stays down until the
// hold has passed.
struct Sim {
  Policy p{};
  Watch w{};
  uint32_t wall{0};
  uint32_t boot_wall{0}; // uptime 0
  bool hold{false};      // this boot follows a rebuild
  bool lease{true};
  bool was_up{false};
  uint32_t up_at{0}; // uptime the participant came up
  uint32_t rx{0};

  // The MIB: announced (so matched once discovered) and/or sending MibStatus at 2 Hz.
  bool mib_present{true};
  bool mib_sends{true};
  bool rebuild_fixes{true}; // a stuck MIB is heard again after our rebuild

  bool estop{false};
  uint32_t still{kForever};
  bool busy{false};

  std::vector<uint32_t> rebuild_at;  // wall
  std::vector<uint32_t> first_rx_at; // wall of the first MibStatus after each boot
  bool rx_this_boot{false};
  int n{0};
  Decision last{Decision::WAIT};

  uint32_t uptime() const { return wall - boot_wall; }

  void tick() {
    if (static_cast<int32_t>(wall - boot_wall) < 0) { // restarting: nothing runs
      wall += kTick;
      return;
    }
    const bool up = lease && (!hold || linkwatch::hold_remaining_ms(p, uptime()) == 0);
    if (up && !was_up)
      up_at = uptime();
    was_up = up;
    const bool matched = up && mib_present && uptime() - up_at >= kDiscover;
    if (matched && mib_sends && wall % 500 == 0) {
      rx++;
      if (!rx_this_boot) {
        rx_this_boot = true;
        first_rx_at.push_back(wall);
      }
    }
    last = w.step(Input{uptime(), rx, up, matched, still, estop, busy});
    if (last == Decision::REBUILD) {
      rebuild_at.push_back(wall);
      n++;
      w = Watch(p, w.carry()); // rtps_comms: the record in .noinit, then esp_restart
      boot_wall = wall + kBoot;
      hold = true;
      was_up = false;
      rx_this_boot = false;
      if (rebuild_fixes)
        mib_sends = true;
    }
    wall += kTick;
  }
  void run_ms(uint32_t ms) {
    for (uint32_t t = 0; t < ms; t += kTick)
      tick();
  }
  // Until the first MibStatus has gone by (the last sample is at wall - kTick).
  void run_until_rx() {
    const uint32_t before = rx;
    while (rx == before)
      tick();
  }
};

} // namespace

int main() {
  const Policy p{};

  // hold_remaining_ms: counted from this boot.
  CHECK(linkwatch::hold_remaining_ms(p, 0) == 15000);
  CHECK(linkwatch::hold_remaining_ms(p, 14999) == 1);
  CHECK(linkwatch::hold_remaining_ms(p, 15000) == 0);
  CHECK(linkwatch::hold_remaining_ms(p, 600000) == 0);

  // Carry: 0 is the first wait; a corrupt one is clamped to the ceiling.
  CHECK(Watch(p, Carry{0, 0}).threshold_ms() == 10000); // grace until heard
  CHECK(Watch(p, Carry{999999, 3}).carry().wait_ms == 60000);
  CHECK(Watch(p, Carry{16000, 1}).rebuilds() == 1);

  // 1. MibStatus flowing: never rebuilds.
  {
    Sim s;
    s.run_ms(10 * 60 * 1000);
    CHECK(s.n == 0);
    CHECK(s.w.rebuilds() == 0);
  }

  // 2. The chair, 2026-12-01: the MIB reboots fast with the same GUID, our proxy for
  //    it stays matched and nothing arrives. First rebuild 8 s after the last
  //    MibStatus, then RTPS down for 15 s, and the MIB heard again after it.
  {
    Sim s;
    s.run_ms(20000);
    s.run_until_rx();
    const uint32_t last_rx = s.wall - kTick;
    s.mib_sends = false; // stuck: matched, silent
    s.run_ms(7700);
    CHECK(s.n == 0);
    s.run_ms(500);
    CHECK(s.n == 1);
    CHECK(s.rebuild_at[0] - last_rx >= 8000 && s.rebuild_at[0] - last_rx <= 8000 + kTick);
    CHECK(s.w.carry().wait_ms == 16000);
    CHECK(s.w.rebuilds() == 1);
    s.run_ms(60000);
    CHECK(s.n == 1);
    CHECK(s.first_rx_at.size() == 2);
    const uint32_t back = s.first_rx_at.back();
    CHECK(back - s.rebuild_at[0] >= kBoot + 15000); // the hold, from the restart
    std::printf("  MIB reboot: rebuild %.2f s after the last MibStatus, heard again after "
                "%.2f s (boot %u ms and discovery %u ms modelled)\n",
                (s.rebuild_at[0] - last_rx) / 1000.0, (back - last_rx) / 1000.0, kBoot, kDiscover);
    CHECK(back - last_rx <= 27000);
    CHECK(s.w.threshold_ms() == 8000); // heard: backoff back to the start
  }

  // 3. A MIB that stays matched and silent for good: silences of 8 s, then 16, 32,
  //    60, 60 s, each counted from the match after the restart and the hold.
  {
    Sim s;
    s.rebuild_fixes = false;
    s.run_ms(5000);
    s.mib_sends = false;
    s.run_ms(15 * 60 * 1000);
    const uint32_t want_silence[] = {16000, 32000, 60000, 60000, 60000};
    CHECK(s.n >= 6);
    for (int i = 0; i < 5 && i + 1 < s.n; i++) {
      const uint32_t gap = s.rebuild_at[i + 1] - s.rebuild_at[i];
      const uint32_t want = kBoot + 15000 + kDiscover + want_silence[i];
      if (!(gap >= want && gap <= want + kTick))
        std::printf("  rebuild %d -> %d: %u ms, want %u\n", i, i + 1, gap, want);
      CHECK(gap >= want && gap <= want + kTick);
    }
    CHECK(s.n <= 15); // ~77 s apiece at the ceiling
    CHECK(s.w.rebuilds() == static_cast<uint32_t>(s.n));
  }

  // 4. A MIB that is really gone drops out of the match when its lease runs out:
  //    nothing to rebuild, and a bench with no MIB never restarts.
  {
    Sim s;
    s.run_ms(5000);
    s.mib_sends = false;
    s.run_ms(6000);
    s.mib_present = false; // lease expired before the 8 s
    s.run_ms(30 * 60 * 1000);
    CHECK(s.n == 0);

    Sim bench;
    bench.mib_present = false;
    bench.run_ms(30 * 60 * 1000);
    CHECK(bench.n == 0);
    CHECK(bench.w.silence_ms(bench.uptime()) == 0);
  }

  // 5. Matched again after a drop is a fresh discovery: the 10 s grace, not 8 s.
  {
    Sim s;
    s.rebuild_fixes = false;
    s.run_ms(5000);
    s.mib_sends = false;
    s.mib_present = false;
    s.run_ms(20000);
    s.mib_present = true;
    const uint32_t matched_at = s.wall; // matched on the next tick, which runs at this time
    s.run_ms(9500);
    CHECK(s.n == 0);
    s.run_ms(1000);
    CHECK(s.n == 1);
    CHECK(s.rebuild_at[0] - matched_at >= 10000 && s.rebuild_at[0] - matched_at <= 10000 + kTick);
  }

  // 6. Never while this HMI's e-stop is engaged; no backoff spent; acts once clear.
  {
    Sim s;
    s.estop = true;
    s.run_ms(5000);
    s.mib_sends = false;
    s.run_ms(10 * 60 * 1000);
    CHECK(s.n == 0);
    CHECK(s.last == Decision::HELD_ESTOP);
    CHECK(s.w.threshold_ms() == 8000);
    s.estop = false;
    s.tick();
    CHECK(s.n == 1);
  }

  // 7. Never within 1 s of a live stick or jog.
  {
    Sim s;
    s.run_ms(5000);
    s.mib_sends = false;
    s.still = 0; // the user keeps pushing
    s.run_ms(60000);
    CHECK(s.n == 0);
    CHECK(s.last == Decision::HELD_MOTION);
    s.still = 999;
    s.tick();
    CHECK(s.n == 0);
    s.still = 1000;
    s.tick();
    CHECK(s.n == 1);
  }

  // 8. Never while a WiFi scan or join holds the radio.
  {
    Sim s;
    s.busy = true;
    s.run_ms(5000);
    s.mib_sends = false;
    s.run_ms(30000);
    CHECK(s.n == 0);
    CHECK(s.last == Decision::HELD_BUSY);
    s.busy = false;
    s.tick();
    CHECK(s.n == 1);
  }

  // 9. The e-stop outranks the stick in what is reported.
  {
    Watch w;
    w.step(Input{0, 1, true, true, kForever, false, false});
    const Decision d = w.step(Input{11000, 1, true, true, 0, true, true}); // past the grace
    CHECK(d == Decision::HELD_ESTOP);
  }

  // 10. Backoff at the ceiling resets to 8 s on one MibStatus.
  {
    Sim s;
    s.rebuild_fixes = false;
    s.run_ms(5000);
    s.mib_sends = false;
    s.run_ms(5 * 60 * 1000);
    CHECK(s.n >= 4);
    CHECK(s.w.carry().wait_ms == 60000);
    while (s.uptime() < 17000 || static_cast<int32_t>(s.wall - s.boot_wall) < 0)
      s.tick(); // up and matched after the hold
    s.mib_sends = true;
    s.run_until_rx();
    CHECK(s.w.threshold_ms() == 8000);
    CHECK(s.w.carry().wait_ms == 8000);
    const int before = s.n;
    const uint32_t last_rx = s.wall - kTick;
    s.mib_sends = false;
    s.run_ms(8500);
    CHECK(s.n == before + 1);
    CHECK(s.rebuild_at[before] - last_rx >= 8000 && s.rebuild_at[before] - last_rx <= 8000 + kTick);
  }

  // 11. No silence while the participant is down (no lease yet, or the hold).
  {
    Sim s;
    s.lease = false;
    s.run_ms(10 * 60 * 1000);
    CHECK(s.n == 0);
    CHECK(s.w.silence_ms(s.uptime()) == 0);
  }

  // 12. Clock wrap (uint32 ms, 49.7 days of uptime).
  {
    Watch w;
    const uint32_t t0 = 0xFFFFFFFFu - 3000;
    w.step(Input{t0, 1, true, true, kForever, false, false});
    w.step(Input{t0 + 250, 2, true, true, kForever, false, false}); // a MibStatus
    CHECK(w.step(Input{t0 + 250 + 7750, 2, true, true, kForever, false, false}) == Decision::WAIT);
    CHECK(w.step(Input{t0 + 250 + 8000, 2, true, true, kForever, false, false}) ==
          Decision::REBUILD);
  }

  std::printf("%s\n", g_fail ? "FAILED" : "ok");
  return g_fail ? 1 : 0;
}
