# Virtual chair

**Rev G — 2026-12-08**

| Rev | Date | Change |
|---|---|---|
| A | 2026-12-03 | First version: the laptop plays the Lift Drive base + STEM seat for the joystick (ProtoBOB), 3D page. |
| B | 2026-12-04 | Virtual joystick: the joystick's own screens in the page, with a stick, a twist and the top button. Runs with no cable (virtual joystick only). |
| C | 2026-12-04 | Base poses run by the base firmware's own pose code (`base_sim.exe`): the 3D moves through the chair's real stages. Press and hold to confirm, then moves run on their own (ProtoBOB). Seat while driving (the panel's checkbox = the joystick's Skunk Works switch). |
| D | 2026-12-04 | Speeds 2x, matching the chair firmware (base linkages 20 °/s, heights 40 mm/s, seat 80 mm/s here, swivel 20 °/s); the hold to start is 1 s; the seat map has forward on the left. |
| E | 2026-12-04 | Two separate tools: `virtual_joystick.html` (open the file, no script: joystick + chair + base pose code all in the page) and the script + `chair3d.html` (the real joystick only). Speed buttons Slow / Fast. |
| F | 2026-12-08 | Matched to the Dec 8 code: today's joystick screens (seat map Rev E, presets from HOME, swivel L1° / Set 0° / R1°); today's base pose code; **seat moves run by the base's own SeatRunner + seat hooks on a seat moved by the seat firmware's own planner** (`LevelTrajectory`: the straight line or the route around the region's edge, 24 °/s, 40 °/s²), replacing the 80 mm/s straight line; the swivel starts with no zero, as after a power-on (base_message.hpp Rev D SWIVEL_ZERO / SWIVEL_JOG). Both tools. |
| G | 2026-12-08 | 3D view fixed for laptops at 150 % display scaling (the chair showed huge and off to the side). Follow keeps the chair in the middle: drag turns around it, scroll / pinch zooms; double-click the 3D to get back to Follow. Both pages. |

Two tools, for the two joysticks:

- **Virtual joystick: `virtual_joystick.html`** — just open the file (double-click, or right-click
  → open in the browser, like the base and STEM consoles). No script, no cable, no network. The
  joystick's own screens, the chair and the base firmware's own pose code all run in the page.
- **Real joystick: `../virtual_chair.py` + `chair3d.html`** — the laptop stands in for the base:
  the joystick talks to it exactly as it talks to the base (`main/base_message.hpp` Rev D + the
  rammp-rtps MibStatus), over the Ethernet cable, and the page (served by the script) shows the
  chair in 3D moving with the joystick. A browser cannot do this on its own: it cannot speak the
  joystick's RTPS (UDP), give it its address (DHCP) or run `base_sim.exe`.

Files:

- `virtual_joystick.html` — the virtual joystick's page (one offline file, ~10.5 MB): the 3D, the
  joystick's screens (`hmi_screen.wasm`), the chair (`web/chair_local.worker`, a JavaScript port
  of the script's `Chair`) and the base's pose code (`base_sim.wasm`), all inside. Built from `web/`.
- `chair3d.html` — the real joystick's page (~6 MB), served by the script (opened as a file it
  says so). Built from `web/`.
- `../virtual_chair.py` — the real joystick's script: answers the joystick as the base firmware
  does (brakes, drive enable, driving, base poses, seat moves, swivel), gives the joystick its
  address (DHCP, as the base does) and serves `chair3d.html`. Standard library only; uses
  `rtps_host.py` / `rammp_rtps.py` from the same folder. **Its `Chair` and
  `web/chair_local.worker` are the same chair: a change to how it answers goes in both.**
- `base_sim.exe` / `base_sim.wasm` — the base's linkages, run by the base firmware's own
  `BaseController` + `PoseRunner` (prototype-fw `base_linkage/main`, the files the board builds)
  on 8 simulated actuators at the firmware's profile (20 °/s, 40 °/s² since 2026-12-04); and the
  joystick's seat moves, run by the base's own `SeatRunner` + `seat_hooks.hpp` on a simulated
  seat (`base_sim/sim/stem_seat.hpp`: STEM_V3's `LevelTrajectory` planner at the seat
  controller's defaults, and the swivel at `SeatSwivel`'s). `.exe` for the script (Windows,
  nothing to install), `.wasm` inside `virtual_joystick.html`. Both from `base_sim/`
  (`base_rig.hpp` is the shared rig).
- `hmi_screen.wasm` — the joystick's screens (~2.4 MB). Built from `hmi_web/`.
- `web/` — the pages' source. `base_kin.js` and `stem_kin.js` are copied verbatim from
  prototype-fw `base_linkage/web/src/app.js` and `STEM_V3/web/src` (shell.html, app3d.js).
  `vjoy.js` (the panel), `vjoy.worker` + `chair_local.worker` (the joystick's thread, with the
  chair in it). Rebuild both pages: `cd web`, `npm install`, then
  `PROTOTYPE_FW=<prototype-fw folder> npm run build` (after rebuilding either `.wasm`).
- `hmi_web/` — the joystick screens' source (see below).

## Run (Windows)

**Virtual joystick:** open `virtual_joystick.html`. That is all.

**Real joystick** (it needs PoE: a PoE switch or injector, with the laptop on the same switch):

1. Once, PowerShell **as administrator** (the adapter name is in `Get-NetAdapter`; on the Anker
   hub it is the USB one):
   ```
   netsh interface ipv4 set address name="Ethernet" static 192.168.4.1 255.255.255.0
   ```
   Undo afterwards: `netsh interface ipv4 set address name="Ethernet" dhcp`
2. Run the script:
   ```
   cd C:\Users\JonathanMarchineck\code\rammp-org\pace-hmi-fw\scripts
   & "C:\Espressif\tools\python\v6.1.1\venv\Scripts\python.exe" virtual_chair.py
   ```
   Allow Python through the firewall when Windows asks, on **Private and Public** networks. The
   page opens (http://localhost:8080). With no adapter on 192.168.4.x the script stops and says so.
3. Power the joystick (or unplug and replug its PoE cable): the top right pill turns green,
   "joystick: 192.168.4.100 · 30/s".

`virtual_chair.py --help` for the options (`--ip`, `--port`, `--no-dhcp`, `--list-interfaces`).
`chair3d.html?demo=1` opened as a file plays a canned run with no script. `?no3d=1` on either
page's address skips drawing the 3D (a machine with no graphics card; the rest still runs).

## Virtual joystick (`virtual_joystick.html`)

The 3D view (both pages): **Follow** keeps the chair in the middle as it drives (drag: turn
around it; two-finger scroll or pinch: zoom). Iso / Side / Top are fixed views (shift + drag
pans). Lost the chair: double-click the 3D, or press Follow.

The left panel is the joystick: its screen (touch it with the mouse), the stick (drag the knob;
it springs back to centre), the stick's top button, and the twist slider (it springs back too). Keys: W A S D or the arrows = the stick, Q / E =
twist, Space = the top button.

- **The screens are the firmware's own**: `components/ui` (the SquareLine export) and
  `main/protobob.cpp`, unmodified, on LVGL 9.5, compiled to WebAssembly. Layout, fonts, colours,
  the seat map, the press-and-hold buttons: the real thing at 720 x 1280. Hold a button with the
  mouse until it fills (1 s); a shorter press does nothing.
- **Seat while driving**: the checkbox under the stick is the joystick's Skunk Works > Seat while
  driving switch (on by default, as on the joystick).
- **The layer around them is ported from `main.cpp`** into `hmi_web/hmi_web.cpp`, function by
  function under the same names: the Locked screen's hold (0.5 s grace + 1 s fill), its ring and
  refusal banner, ProtoBOB's release / brake / ENABLE / follow-the-brakes, the stick's dead
  zones and "let go before it drives", XYTwist every 33 ms, the band, speed and the
  Slow / Fast buttons. A change to that part of `main.cpp` has to be copied across.
- **Not in it**: the menu (the burger key brakes, as in ProtoBOB, but no menu opens), Skunk
  Works (ProtoBOB is always on; Seat while driving is the checkbox), stick focus navigation, sounds and haptics (a refusal flashes
  the screen's frame red, a completed hold green), the e-stop.
- **The chair is in the page**: `web/chair_local.worker` (the script's `Chair`, ported) with the
  base firmware's pose code and seat moves (`base_sim.wasm`), in the joystick's own thread, so a
  slow 3D view does not slow either. The base's stored routes are worked out as the page loads
  (~0.2 s).

Rebuilding `base_sim.wasm` (with `base_sim.exe`, after a change to base_linkage's pose code or
seat moves, or the seat's planner): the same clang, then
`BASE=<prototype-fw>/base_linkage ./base_sim/build_web.sh` (it finds `STEM_V3` next to
`base_linkage`, and the rammp-rtps messages in `external/`), then rebuild the pages.

Rebuilding `hmi_screen.wasm` (after a change to `protobob.cpp` or `components/ui`): Linux or
WSL with clang 18 and the wasm32 libraries (`apt install clang lld wasi-libc
libc++-18-dev-wasm32 libc++abi-18-dev-wasm32 libclang-rt-18-dev-wasm32`), an LVGL v9.5.0
checkout, then `LVGL=<lvgl> ./hmi_web/build.sh` (it finds the rest of pace-hmi-fw itself), then
rebuild the pages (`web/`).

## What is and is not simulated

Simulated the way the base answers: MibStatus (INITIALIZING 1 s, ERROR "BRAKES ON" while the
brakes are on, IDLE, ENABLED), release 0.8 s, ENABLE only at HOLO / FWD and only after the stick
has been back to centre, the stick mapping and speed caps (holonomic 0.15 m/s 15°/s, forward
0.25 m/s 20°/s, × 50/75/100 % profile), the 500 ms stick timeout, the 300 ms dead-man on every
move, seat moves while driving (base Rev L: ENABLE does not stop a seat move, DISABLE does).

**Seat moves are the firmware's own** (`base_sim`): the base's `SeatRunner` (seat_runner.hpp:
the dead-man, one shots, "OUTSIDE THE SEAT'S RANGE", "JOG TOO LARGE", "STOPPED SHORT", the
pose read every 500 ms, so the joystick's map dot moves in steps as on the chair) and its
`seat_hooks.hpp` (the frames, the route-region check), on a seat moved by STEM_V3's own
`LevelTrajectory` with `StemController`'s checks and defaults: the straight line when it stays
inside the operable range, else the route around the region's edge; 4 rpm = 24 °/s on the
fastest pair (cap 36), 40 °/s²; the controller's refusals ("unreachable", "outside position
limits"). The seat starts at its HOME (M3 120, 290). The swivel as `SeatSwivel`: 20 °/s, ±90°,
jogs at 5 °/s, and **no zero at start** (as after a power-on): Turn seat is refused ("swivel
zero not confirmed since boot") until Set 0°; L1° / R1° work without it. The chair's log shows
the runner's lines and the plan ("seat plan: 2.0 s, straight" / "routed around the region's
edge").

**Base poses are the firmware's own** (`base_sim.exe`): the stored routes worked out at start as
the board does after boot (0.1 s here, ~1 min on the board), the same stages in the same order
and at the same speed — HOLO → FWD: the middles move forward lifted, ramp down and come straight
down onto the floor, then the front corners rise; FWD → HOLO the reverse, front corners down
first (four wheels always down); FWD ↔ HOME through HOLO; heights as one level plane — the same
allowed moves and refusal reasons, the stick or another request stopping a move, and the re-plan
from where a move was stopped. The chair's log panel shows the runner's own lines ("pose FWD:
step 2/4: ML + MR ..."). If `base_sim.exe` is missing or will not start, the log says so and the
3D falls back to a straight blend between poses (NOT the chair's stages).

Rebuilding `base_sim.exe` (after a change to base_linkage's `pose_runner`, `pose_planner`,
`base_controller`, `base_geometry`, `base_calibration`, `seat_runner` or `seat_hooks`, or
STEM_V3's `level_trajectory`, `route_planner`, `operable_region` / `operable_range` or `ik_5bar`,
so the 3D keeps moving as the chair does): Linux or WSL with g++ 13 and
`g++-mingw-w64-x86-64-posix`, then `BASE=<prototype-fw>/base_linkage ./base_sim/build.sh`.
`base_sim/sim/stem_seat.hpp` copies `StemController`'s and `SeatSwivel`'s defaults and refusal
texts: check it when those change.

Not simulated: CAN, the e-stop, motor torque and load (the simulated actuators always keep up);
for the seat, the drives' lag behind the streamed plan and the level guard (the sim follows the
plan exactly, so a real move may take a little longer), the stop ramp (the sim stops at once),
the swivel motor's own ramp, and where the seat was left (the sim always starts at HOME).

**The seat's place on the base is a guess**: neither CAD has the mounting, so the seat stands
centred on the linkage platform, facing forward. `?seatdx=&seatdy=&seatdz=` (mm; +x rear, +y up,
+z left) on the page's address moves it.
