# pace-hmi-fw

<img src="docs/screenshots/LockedScreen.png" alt="Locked screen" width="200"> <img src="docs/screenshots/MenuOverlay.png" alt="Burger menu" width="200"> <img src="docs/screenshots/DriveScreen.png" alt="Drive screen" width="200">

Firmware for the RAMMP wheelchair HMI: an M5Stack Tab5 (ESP32-P4) on the [RAMMP HMI PCB](https://github.com/rammp-org/pace-hmi-pcb).

## Hardware
- Tab5 (ESP32-P4), 720x1280 portrait touch panel
- 3D hall joystick (X / Y / twist) on the ADCs, up to 4 buttons on GPIO
- RTPS over WiFi (the Tab5's own ESP32-C6) or W5500 SPI Ethernet: see [Network](#network)
- DRV2605 haptic motor over I2C

## Build and flash
- Clone with the shared RTPS spec: `git clone --recursive` (or `git submodule update --init`).
- With ESP-IDF v6.0: `idf.py build flash monitor`
- Without a toolchain: download the programmer from **Actions → Build and Package Main → Artifacts** and run it.
- Or put the [release](https://github.com/rammp-org/pace-hmi-fw/releases) images in `precompiled/` and run `.\flash_precompiled.ps1` (needs esptool v5+).

### Updates over Ethernet

Once a board runs this firmware it no longer needs its USB port for updates. It serves the same service link as the MIB and the PACE RACERs (`components/service_link`: espp's `OtaService` on tcp :5555, `PACE?` discovery on udp :5556), so the same tools reach all three.

```
python scripts/ota_push.py find                          # boards on the LAN: address, firmware, slot
python scripts/ota_push.py flash build/rammp-hmi-p4.bin  # write the other slot, restart, confirm
python scripts/ota_push.py rollback                      # back to the previous image
```

- **Once, over USB:** a board on the old single-app partition table needs `idf.py flash` (or the programmer) one last time, for the two-slot table and the rollback bootloader. Its calibration and settings are copied to the new storage partition at the first boot.
- **Not while driving:** the board refuses an update while the MIB reports the chair being driven.
- **Rollback:** a new image confirms itself after 20 s with RTPS up (`ota_push.py` confirms it sooner). One that never gets that far loses to the previous image at the next reset.

## Screens

The UI follows RAMMP UI spec V2. Every screen has the same frame: the status bar, the **DRIVE / STATE** band, the screen's own content, and the **burger key** at the bottom, which opens the menu. [docs/ui-architecture.md](docs/ui-architecture.md) explains how it all works: where the screens come from, how the menu is built, how touch and the joystick move around, and how the chair's state reaches the screen.

- **Driving**: on the Locked screen, **hold the joystick button** until the ring closes. The MIB decides: the Drive screen opens only once it says the chair is driving. Hold the button again on the Drive screen to stop. While driving, the burger key asks the MIB to stop first, and the menu opens once it has.
- **Moving around**: touch, or the joystick. Push to move the highlight, press the button to select. Down past the last item reaches the burger key.
- **Refusals**: a greyed row or button refuses with a double click (heard and felt), and a banner says why.
- The UI is designed in [pace-hmi-gui](https://github.com/rammp-org/pace-hmi-gui) (`tools/build_ui.py` + SquareLine Studio); `components/ui/` is its export, brought in with `import_ui.ps1`. Don't edit it here.

| | | |
|:--:|:--:|:--:|
| <img src="docs/screenshots/LockedScreen.png" width="200"> | <img src="docs/screenshots/MenuOverlay.png" width="200"> | <img src="docs/screenshots/DriveScreen.png" width="200"> |
| Locked: push and hold the stick to drive | The burger menu | Drive: speed, range, drive mode |
| <img src="docs/screenshots/SeatScreen.png" width="200"> | <img src="docs/screenshots/SeatAxisScreen.png" width="200"> | <img src="docs/screenshots/SkunkWorksScreen.png" width="200"> |
| Seat Functions | One motion: jog, presets, "<" back | Skunk Works: one-press actions |
| <img src="docs/screenshots/SettingsScreen.png" width="200"> | <img src="docs/screenshots/DiagnosticsScreen.png" width="200"> | <img src="docs/screenshots/LogScreen.png" width="200"> |
| UI Settings | Live MCB diagnostics | System log |
| <img src="docs/screenshots/BenchGateScreen.png" width="200"> | <img src="docs/screenshots/BenchMotorsScreen.png" width="200"> | <img src="docs/screenshots/JoystickScreen.png" width="200"> |
| Bench: the PIN | DEBUG ACTUATORS | Joystick test and CALIBRATE |
| <img src="docs/screenshots/InternetScreen.png" width="200"> | <img src="docs/screenshots/InternetPassword.png" width="200"> | |
| Internet Settings: the link and its status | Joining a WiFi network | |

### The burger menu

| row | opens |
| --- | --- |
| Drive | the Drive screen while driving, else the Locked screen; greyed while the MCB could not drive |
| Seat Functions | the four seat motions, and Seat / Swivel: the stick straight to the seat or the swivel while the MIB is idle; greyed while the MCB could not move the seat |
| Bench | the PIN (1234), then DEBUG ACTUATORS: step each actuator with - / + |
| Diagnostics | live readings from the MCB |
| Internet Settings | Ethernet or WiFi, the WiFi network, and the link's status: see [Network](#network) |
| Joystick | the stick test; press and hold CALIBRATE (or the stick button) to calibrate |
| Log | the last 500 serial log lines |
| Skunk Works | one-press actions from `main/actions_spec.h`: haptic test, self test, seat up, FPS counter, restart |
| UI Settings | the settings below |

**DRIVE** in the band goes home from anywhere.

### UI Settings

| row | what it does |
| --- | --- |
| Brightness | backlight 5-100 %; the side button and RTPS can set it too |
| Theme | Dark or Day |
| Menu slide | animate the menu opening (off = instant) |
| Flip screen | turn the picture and touch 180 degrees, for a unit mounted upside down |
| Stick sensitivity | 1-10: how far the stick moves before the highlight does |
| Stick left/right, Stick fwd/back | mirror an axis |
| Stick axes | swap X and Y |
| Sounds | touch and joystick clicks; warnings sound either way |
| Start driving | Stick (default): push and hold the stick forward on the Locked screen; Button: hold the stick button. The stick drives only once it has been let go |

Every row is one line in `main/settings_spec.h`, and every value is saved in LittleFS (`/storage`), so it survives a reboot. The stick mapping rows are refused while driving.

## Network

RTPS runs over one link, chosen in **Internet Settings** and brought up at boot:

- **Ethernet** (the default): the W5500 on the M5-Bus header.
- **WiFi**: the Tab5's ESP32-C6, over SDIO through esp_hosted, 2.4 GHz only.

Changing the choice is saved at once and takes effect on the next boot: **Restart to apply** appears while the link in use is not the one chosen.

The top bar shows the link in use on every screen: `BT · ETH` or `BT · WI-FI`.

**Joining a WiFi network**, on the Tab5 itself: Internet Settings → the WiFi network row scans and lists what it hears, strongest first. Pick one, type its password (shown as typed) and press OK. The HMI tries it first, and saves it (`/storage/wifi.txt`) only once it has joined; a wrong password says so and the old network stays. This works on either link: on Ethernet the C6 joins only to prove the password, then lets go, and takes no address.

With no network saved, the one built into your local `sdkconfig` is used (never `sdkconfig.defaults`):
```
CONFIG_HMI_WIFI_SSID="my-network"
CONFIG_HMI_WIFI_PASSWORD="my-password"
```
(or `idf.py menuconfig` → RAMMP HMI). With neither, WiFi means Ethernet. A network with a login page (captive portal) will not work; a PC's Mobile Hotspot does, and puts the bench PC on the same subnet.

The serial log says which link came up (`Network: WiFi`), the C6's firmware, the RSSI and the lease. A lost network is rejoined on its own, and a lease that comes back with a different address moves RTPS to it within 2 s. The self test's `net.wifi_rssi` checks the signal on WiFi. Power save is off on the C6, but an access point that sleeps or shares its radio (a laptop hotspot also on another network) still delays frames to the next beacon: `rtps.rtt_*` shows it.

## RTPS

- The shared spec is [rammp-rtps](https://github.com/rammp-org/rammp-rtps), the git submodule `external/rammp-rtps`. It follows rtps `main`: Dependabot opens a PR whenever `main` moves, and CI builds it. Before a release, merge the open bump, or bump by hand with `git submodule update --remote external/rammp-rtps`.
- `messages/joystick_message.hpp` there holds the joystick's commands, the shared tables and Diagnostics; `messages/mib_message.hpp` holds `rammp::MibStatus`, the chair's own state. Between them they are everything the MIB and the HMI share, and the first has an espp example at the top.
- `main/hmi_rtps_spec.hpp` adds what only this HMI needs: timing, display limits, the bench self-test topics.
- Messages are plain C++ structs serialized by espp/cdr as **XCDR1** (classic CDR), so any DDS / ROS 2 stack can talk to it.
- Every topic is best-effort; the MCB resends its state periodically. The four `rt/` topics are ROS 2 facing: the Jetson reads `MibStatus`, the stick and the e-stop, and sends `DriveCommand`, with no bridge. The others are espp-only.
- The MCB owns the chair's state; the HMI shows it and asks for changes.

| topic | type | direction | carries |
| --- | --- | --- | --- |
| `rt/rammp/mib/status` | `MibStatus` | MIB → HMI and ROS 2, 2 Hz | system state, active profile, seat position, speed, clock, error text |
| `rt/base/battery_state` | `sensor_msgs/BatteryState` | MIB → HMI and ROS 2, 2 Hz while it has a reading | the chair battery: voltage, percentage (the top bar shows it) |
| `rammp/mcb/diagnostics` | `Diagnostics` | MIB → HMI, 2 Hz | readings for each `RAMMP_DIAG_TABLE` row |
| `rt/rammp/joystick/xy_twist` | `XYTwist` | HMI → MIB and ROS 2, ~30 Hz | calibrated X / Y / twist (-1..+1), buttons |
| `rt/estop` | `EStop` | HMI and MIB → everyone, 10 Hz | the robot-wide e-stop: each node's state, source and reason; the MIB's clear ([docs/plans/estop.md](docs/plans/estop.md)) |
| `rt/rammp/drive_command` | `DriveCommand` | HMI (and the Jetson) → MIB, per request | the drive state asked for (disable, enable, push assist; the Jetson asks for autonomy), and the drive profile |
| `rt/rammp/seat_command` | `SeatCommand` | HMI (and the Jetson) → MIB, per press | put seat axis N at an absolute target |
| `rammp/hmi/counter`, `command`, `brightness` | `std_msgs/UInt32` | bench PC | heartbeat, self-test run / ping, backlight % |
| `rammp/selftest/report` | `SelfTestReport` | HMI → PC | one per self-test check |

Example: an MCB (same espp / ESP-IDF stack) sending Diagnostics:

```cpp
#include "rtps_pubsub.hpp"
#include "messages.hpp" // rammp-rtps

espp::RtpsParticipant rtps({.interface_address = my_ip});
rtps.start();
const auto &topic = rammp::kMcbDiagnostics; // a Topic<rammp::Diagnostics>
espp::Publisher<rammp::Diagnostics> pub(rtps, {.topic = topic.name, .type_name = topic.type});

pub.publish({.seq = seq++, .items = {{.values = {305, 150, 450}}}}); // T1: 30.5 C, 1.50 A, 45.0 deg
```

Receiving works the same way: `espp::Subscriber<rammp::SeatCommand>` with an `.on_message` callback.

The spec is C++20 and strictly typed:
- Every enum is scoped with a fixed wire width (`enum class MibSystemState : uint8_t`), so a raw number or the wrong enum does not compile.
- Every topic carries its message type (`Topic<MibStatus>`), so the wrong message or handler for a topic does not compile.
- Timings are `std::chrono::milliseconds`; names come from typed `to_string(...)` overloads.

How the messages reach the screens:
- **MibStatus** → the status labels on every screen, the drive speed, the seat numbers, the error banner, and the TopBar clock. One message carries the lot.
- No MibStatus for 2 s → "RTPS LINK LOST"; Drive and Seat are refused.
- `MibSystemState` is the interlock: the chair drives from the joystick only in `ENABLED` or `SHARED`, and the MIB disables manual seat control while it is driving, so the seat screen needs `IDLE`. Every other state bars both.
- The MIB decides whether the chair drives, both ways. The DriveScreen is a view of one fact: it opens whenever the state is `ENABLED` or `SHARED` and closes when it stops being either, whoever asked — so the screen can never disagree with the chair.
- `AUTONOMOUS` and `ESTOP` keep the HMI locked, with a banner up for as long as they last. In `AUTONOMOUS` the stick goes to the MIB whatever the screen, so touching it hands control back; that push or press does nothing else on the HMI until it is let go. A state this firmware does not know reads neutral ("---") and bars both.
- `PUSH_ASSIST` (an assistant drives from the push handle) is asked for from the Skunk Works tile "Push assist", from `IDLE`, and locks the HMI with a banner like `AUTONOMOUS`. Its screen is left only through the MIB, like Drive: the "Start driving" input (any stick movement, or a press of the button) asks to end it, and so does the burger key, which opens the menu once out. A refused exit, the other input and the band get the refusal sound, and the screen stays.
- Holding the joystick button on the Locked screen sends a **DriveCommand** and waits. Leaving is a request too: the button hold on the Drive screen, or the burger key there, sends `DISABLE`, and the screen closes only when the MIB actually stops, so a refused exit keeps you on the drive screen.
- Picking a drive mode (Manual = `HIGH`, Assist = `NORMAL`, Auto = `LOW`) sends a `DriveCommand` carrying it, and the three buttons highlight `MibStatus.active_profile` — what the MIB reports, never what was pressed. A profile the chair refuses never lights up.
- Three refusals get the error banner for 3 s, with the MIB's own `error_message` when it sent one: **DRIVE REFUSED: NOT GRANTED** (asked, never got `ENABLED`) and **DRIVING STOPPED** (the MIB disabled driving by itself) on the Locked screen, and **EXIT REFUSED** on the drive screen itself.
- **MibStatus.current_seat_state** → the numbers on the seat screen and the DEBUG ACTUATORS rows. The MIB owns every position: a press asks, and the number moves when the next status says the seat did. A refusal reaches the HMI as an axis that did not move — there is no per-request verdict on the wire.
- Each seat press sends a **SeatCommand** with an **absolute** target, so a step button and a preset are the same message, and a lost or repeated one cannot drift the seat.
- The wire carries the seat in whole units (degrees, millimetres); the screens step and draw raw integers, converted at the wire boundary by `seat_raw()` / `seat_units()`.
- **Diagnostics** → the DIAGNOSTICS rows; the rate label shows the arrival Hz.
- No Diagnostics for 2 s → every row turns red and blinks.
- **XYTwist** goes out continuously once the MCB is found.

### Adding a seat axis or a diagnostics item

One row in `messages/joystick_message.hpp` (rammp-rtps); the HMI screens and the Python tools pick it up.

```c
// RAMMP_SEAT_AXIS_TABLE: X(id, NAME, short, label, min, max, step, decimals, unit)
  X(4, HEADREST, "M5", "Headrest", 0, 900, 25, 1, "deg")

// RAMMP_DIAG_TABLE: D(id, NAME, short, label, unit1, dec1, unit2, dec2, unit3, dec3)
  D(3, TEST_4, "T4", "Test actuator 4", "Temp [C]", 1, "Current [A]", 2, "Pos [deg]", 1)
```

- `id` is the next number, in table order.
- Every row except the last ends with `\`.
- Values are raw integers in units of 10^-decimals `unit` (250 with 1 decimal is 25.0).
- A diagnostics unit of `""` hides that reading.
- A diagnostics item is one row and nothing else: the MIB sends one more `Diagnostics.items` entry, in table order.
- A seat axis is two edits, because the seat is named fields rather than a sequence: the table row, and the matching field in `rammp::SeatState` plus its `case` in `rammp::seat_field()`. The table's rows are that struct's fields, in that order.
- A seat axis also takes the next free button on the seat screen, in table order; past the fourth there is no button for it yet, and it appears only on the DEBUG ACTUATORS page.

## Testing

| command | what it does |
| --- | --- |
| `python scripts/rtps_mcb_gui.py` | plays the MIB: system state, drive requests, error banner, seat, diagnostics, drive view |
| `python scripts/rtps_selftest.py` | runs the self test over RTPS (exit 0 = pass) |
| `python scripts/rtps_mcb_sim.py` | CLI version of the GUI (`--cycle` walks every state) |
| `python scripts/rtps_adc_plot.py` | live joystick plot (needs matplotlib) |
| `python scripts/ota_push.py find` | boards answering on the LAN; `flash <image>` updates one over Ethernet (see Build and flash) |
| `python scripts/hmi_ui.py shot out.png` | the board's screen, and taps / keys / `walk`, over TCP; needs `CONFIG_HMI_REMOTE_UI` in your local `sdkconfig` (never in `sdkconfig.defaults`) |
| `cd sim; python run.py` | the old screens on a PC, parked since spec V2 ([sim/README.md](sim/README.md)) |

<img src="docs/screenshots/McbSimGui.png" alt="MCB simulator" width="480">

- ROS 2 tools (`ros2 topic echo`, a bag) do not see the HMI's topics: the HMI ignores ROS 2 participants, so one that starts or stops does not disturb the stick. The Python tools above still reach it. `CONFIG_HMI_RTPS_ROS_PEERS` in a local `sdkconfig` turns that off for a bench.
- Nothing arriving? The PC picked the wrong network adapter: set **Via** in the GUI, or `--advertised-address <PC_IP>`.
- The serial log shows the link (WiFi or Ethernet), the IP, and every MCB status change.
