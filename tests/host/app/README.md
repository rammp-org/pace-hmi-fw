# The whole firmware on a PC, compared with a release

`compare.py` answers one question: does this tree behave like that release? It builds both for
the PC, plays the same sessions to both, and compares everything they do.

```sh
idf.py reconfigure                                # once: fetches managed_components/
python3 tests/host/app/compare.py                 # walk, tour and 60 random sessions
python3 tests/host/app/compare.py --seeds 1-1000  # more random sessions
python3 tests/host/app/compare.py --only walk --shots ~/shots   # and save pictures of both
```

Needs cmake, ninja, g++ 14 or later and git. The first run builds both trees (about 600 files each); after
that a run takes seconds. A session that differs keeps its script and both traces in
`~/hmi-build/app-compare/`, and the first difference is printed with the lines before it.

## What runs, and what does not

The real `main.cpp`, components, LVGL, espp and SquareLine export run unchanged, with every task
at its own priority. Replaced: the board (`board.cpp`), ESP-IDF (`idf_fake.cpp`, `fakes/`) and
the network with the MIB behind it (`net.cpp`; its e-stop latch is the real estop-core).

Compared, to the microsecond of simulated time: every frame drawn, log line, stick, drive, seat
and jog message, e-stop heartbeat, sound, haptic register write, file, brightness change, task
(name, stack, priority, core) and restart.

**Not covered:** the RTPS wire (`tests/host/rtps_spec` checks the bytes), Ethernet and WiFi
drivers, DMA and the display itself, memory use, and how long code takes: here code takes no
time and only waits do. Those need the bench.

`sdkconfig.h` is the part of the release build's configuration that the app and LVGL read, for
both trees. A change to `sdkconfig.defaults` does not reach this test: check it on the board.

## The sessions (`scripts.py`)

- `walk`: every screen, a drive, an e-stop, a latch, a fault, a lost link.
- `tour`: the long procedures (calibration, self test, WiFi, push assist, seat control) and the
  requests a MIB refuses.
- `random-N`: seed N; touches, stick, buttons, e-stop presses, MIB states and link failures, with
  random saved settings. Every third one also shifts mutex hand-overs, for other legal task orders.

Together 60 random sessions, the walk and the tour run about 94% of `main.cpp`'s lines.

One script line is `<ms> <command>`: `touch X Y`, `release`, `stick H V T` (raw mV; forward is
low), `button 0|1`, `light 0|1`, `gpio PIN LEVEL` (GPIO2 low = e-stop pressed), `adc 0|1`,
`shot NAME`, `end`, and the network's `mib …`, `latch …`, `link N|-1`, `wifi 0|1`, `battery …`,
`diag …`, `motors …`, `selftest`, `brightness N` (`net.cpp`).

## When a difference is wanted

A pull request that changes behaviour on purpose fails here. Check that the printed difference
is the intended one, then move `REFERENCE` in `compare.py` to a commit that has it, in the same
pull request, and say why.

## How it stays repeatable (`sched.cpp`)

Every task is a real thread, but one runs at a time and time is simulated: it moves on only when
all of them wait. `sched.cpp` replaces the pthread, sleep and clock calls underneath
`std::thread` and `std::mutex`, so the firmware needs no change. It exits 3 with a message on a
deadlock or on a task that polls the clock without waiting.
