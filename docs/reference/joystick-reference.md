# RAMMP Joystick (PACE HMI): Reference

| | |
|---|---|
| **Describes** | Firmware [pace-hmi-fw v6.1.0-alpha](https://github.com/rammp-org/pace-hmi-fw/releases/tag/v6.1.0-alpha) (2026-12-08) and PCB pace-hmi-pcb v0.2.0 "Pyxis" (2026-11-20) |
| **Status** | Research prototype, alpha. Not certified for clinical or commercial use |
| **Last updated** | 2026-12-08 |

> **Reusing this document.** Each section stands on its own, so you can copy it into a
> system-level document as it is. The diagrams are [Mermaid](https://mermaid.js.org) text
> blocks: GitHub renders them, and you can edit them like code. Pictures are in `img/` and
> `../screenshots/`. Every number is tied to the versions above. Check the release notes
> before reusing a number with a later version.

---

## 1. Summary

The **RAMMP joystick** (also called the **HMI**, human-machine interface) is how the rider
controls the RAMMP robotic wheelchair. It has four parts:

- a **3-axis hall-effect joystick** (forward/back, left/right, twist) with a push button;
- a physical **emergency-stop (e-stop) switch** that stops the whole robot;
- a **5-inch touch screen** (M5Stack Tab5, built around the ESP32-P4 microcontroller);
- a custom **interface PCB** (the PACE HMI PCB). It connects the stick, the e-stop switch and
  a vibration motor, and joins the chair's Ethernet network. One cable carries power and data
  (PoE, Power over Ethernet).

The joystick sends the rider's commands over the chair's network to the **MIB** (MEBot
Interface Board), the controller that drives the motors. It also shows the chair's state on
the screen. It uses the same messaging standard as ROS 2, the robot software framework on the
chair's onboard computer, so that computer reads the stick directly, with no bridge.

**The single most important design rule: the MIB owns the chair. The joystick only asks, and
only shows what the MIB reports.** The joystick never moves a motor and never assumes a
request worked. If the joystick goes silent, the MIB stops the chair.

### Key facts

| | |
|---|---|
| Inputs | 3-axis hall joystick + its button, physical e-stop switch (connector J2), touch screen |
| Outputs | 720×1280 touch screen, vibration motor (haptics), click and warning sounds |
| Processor | ESP32-P4: dual-core RISC-V at 360 MHz, 16 MB flash, PSRAM (external RAM) |
| Link to the chair | Ethernet (default, W5500 controller on the PCB) or WiFi (the Tab5's ESP32-C6) |
| Power | PoE, 48 V from the network switch; one cable powers the whole unit |
| Protocol | RTPS (the wire protocol of DDS and ROS 2), CDR encoding; shared message spec `rammp-rtps` |
| Stick rate | 30 Hz to the MIB and ROS 2; longest cycle 36 ms measured on the chair |
| Safety | Robot-wide e-stop at 10 Hz (300 ms timeout); MIB stops the chair on a silent joystick |
| Updates | Firmware updates over Ethernet, two firmware slots, automatic rollback |
| Self test | 54 built-in checks (network, timing, memory, stick, haptics, display) |
| Firmware | C++20 on ESP-IDF 6.0 (Espressif's SDK), LVGL graphics, espp component library |
| Hardware design | KiCad, 4-layer PCB, assembled by JLCPCB; PoE module soldered by hand |
| Reliability so far | 58 h bench soak with no reboot, crash or leak (v6.0.0-alpha) |

---

## 2. Where it sits in the chair

```mermaid
flowchart LR
    rider([Rider])
    subgraph HMI["RAMMP joystick (HMI)"]
        stick[3-axis joystick<br/>+ e-stop switch]
        tab5[Tab5 touch screen<br/>ESP32-P4]
        pcb[PACE HMI PCB<br/>Ethernet + PoE]
        stick --> pcb --> tab5
    end
    net{{Chair Ethernet network<br/>PoE switch}}
    mib[MIB<br/>MEBot Interface Board]
    ros[Onboard computer<br/>Jetson, ROS 2]
    other[Other ROS 2 nodes<br/>e.g. the arm]
    motors[Motor controllers<br/>drive, seat, legs]

    rider <--> HMI
    pcb <-->|RTPS over Ethernet<br/>power over the same cable| net
    net <--> mib
    net <--> ros
    net <--> other
    mib --> motors
```

| Node | Role | What it exchanges with the joystick |
|---|---|---|
| **MIB** | Owns the chair: drive, seat, legs, the e-stop latch | Receives stick, drive and seat requests. Sends chair state, battery and diagnostics |
| **Onboard computer** (Jetson, ROS 2) | Autonomy and higher-level software | Reads the stick, the chair state and the e-stop. Can request driving too |
| **Other nodes** (e.g. the arm) | Robot functions | Share the robot-wide e-stop |

Everything uses a publish/subscribe model on named **topics**. No node calls another directly.
Any node can listen, which is how ROS 2 tools see the joystick's traffic (for example
`ros2 topic echo /estop`).

---

## 3. What the rider sees and does

<img src="../screenshots/LockedScreen.png" width="180"> <img src="../screenshots/DriveScreen.png" width="180"> <img src="../screenshots/MenuOverlay.png" width="180"> <img src="../screenshots/SeatScreen.png" width="180">

*Locked screen · Drive screen · Menu · Seat Functions*

Every screen has the same frame: a status bar (link, battery, clock), a **DRIVE / STATE** band,
the screen's content, and a **menu key** at the bottom.

| Task | How |
|---|---|
| **Start driving** | On the Locked screen, push and hold the stick forward (default), or hold the stick button (a setting). The joystick *asks* the MIB. The Drive screen opens only once the MIB reports that the chair is driving |
| **Stop driving** | Hold again on the Drive screen, or press the menu key. The screen closes only when the MIB has actually stopped |
| **Drive mode** | Manual / Assist / Auto speed profiles. The highlight shows the profile the MIB reports, never just the button pressed |
| **Seat** | Seat Functions: each motion has jog buttons and presets. Each press asks for an absolute target position, and the number on screen moves only when the MIB reports that the seat moved. Seat and Swivel can also be driven straight from the stick |
| **Navigate** | Touch, or the stick: push to move the highlight, press the button to select |
| **Refusals** | A greyed item refuses with a double click (heard and felt), and a banner says why (e.g. "DRIVE REFUSED: NOT GRANTED") |
| **Emergency stop** | Press the physical e-stop switch: the whole robot stops at once and E-STOP shows on every screen. Only the MIB can clear it, and not while the switch is still pressed (see §4.3) |
| **Other modes** | Autonomous, Shared, Push assist and E-stop are each shown with their own screen or banner (see §4) |

**Menu:** Drive, Seat Functions, Bench (actuator jog, behind a PIN), Diagnostics (live MIB
readings), Internet Settings (Ethernet / WiFi), Joystick (test and calibrate), Log (last
500 log lines), Skunk Works (one-press actions such as the self test and push assist), and UI
Settings.

**UI Settings** (saved across reboots): brightness, Dark/Day theme, menu animation, flip the
screen 180° for upside-down mounting, stick sensitivity for menus, mirror or swap the stick
axes, sounds on/off, and how driving starts (stick or button). The stick mapping can't be
changed while driving.

---

## 4. Safety model

The joystick is designed so that **losing it, or any message from it, stops the chair rather
than moving it.**

### 4.1 The MIB decides; the joystick asks

- Every change of state is a **request**: start or stop driving, change the profile, move the
  seat. The screen follows what the MIB *reports*, so it can never disagree with the chair.
- Seat requests carry an **absolute** target, so a lost or repeated message can't make the seat
  drift.
- If the stick is still pushed at the moment the MIB grants driving, it drives nothing until it
  has returned to centre.

### 4.2 Chair states (reported by the MIB)

| State | Stick drives? | Seat from the joystick? | Joystick shows |
|---|---|---|---|
| IDLE | No | Yes | Locked screen |
| ENABLED | Yes | No | Drive screen |
| SHARED (rider + autonomy blended) | Yes | No | Drive screen |
| AUTONOMOUS (onboard computer drives) | No; touching the stick hands control back | No | Locked + banner |
| PUSH_ASSIST (an assistant pushes) | No | No | Locked + banner |
| ESTOP | No | No | Locked + E-STOP banner |
| INITIALIZING, ERROR, or unknown | No | No | Neutral, both refused |

### 4.3 Robot-wide emergency stop

- Any node can **engage** the e-stop. On the joystick, the **physical e-stop switch** does it:
  a press engages the robot-wide stop at once (read by interrupt, not polled).
  - The switch plugs into connector **J2** on the PCB and switches to ground. It goes on
    GPIO2 (default) or GPIO47, and can be normally-open (default) or normally-closed. Both
    are set in Settings and can be changed only while the joystick is locked (not driving).
- **Only the MIB clears it**, through a clear handshake, so a node can't clear a stop it
  didn't create. While the joystick's switch is still pressed, a clear is refused.
- The joystick sends an e-stop **heartbeat every 100 ms**. If the MIB hears nothing for
  **300 ms**, it treats the joystick as engaged (deadman). One lost message is not enough to
  trip it.
- While the e-stop is active, the joystick sends a centred stick, turns any "enable" into
  "disable", drops seat requests, and shows E-STOP on every screen.

### 4.4 Loss of communication

| Failure | Result |
|---|---|
| Joystick silent (crash, cable cut, network stall) | MIB stops driving (stick timeout) and latches the e-stop (300 ms deadman) |
| A stick reading fails | Nothing is published for that cycle. A stale value is never resent |
| No chair status for 2 s | Joystick shows "RTPS LINK LOST" and refuses Drive and Seat |
| Firmware update attempted while driving | Refused |

---

## 5. Hardware

<img src="img/pcb-hmi-pcb.png" width="45%"> <img src="img/pcb-hmi-pcb-connectors.png" width="45%">

*PACE HMI PCB v0.2.0: top render (left) and connector side (right): joystick connector,
two JST SH connectors, RJ45 with PoE.*

### 5.1 Block diagram

```mermaid
flowchart LR
    joy[APEM HF44S10<br/>3-axis hall joystick + button]
    btn[E-stop switch]
    hap[Vibration motor]
    rj45[RJ45 jack<br/>with magnetics]
    subgraph PCB["PACE HMI PCB"]
        poe[AG9712-FL<br/>PoE module 48 V → 10 V]
        buck[Buck 10 V → 5 V]
        ldo[LDO 5 V → 3.3 V]
        eth[W5500<br/>Ethernet controller]
        drv[DRV2605<br/>haptic driver]
    end
    subgraph TAB5["M5Stack Tab5"]
        p4[ESP32-P4<br/>ADC, SPI, I2C, GPIO]
        c6[ESP32-C6<br/>WiFi]
        lcd[720×1280 touch screen]
    end

    joy -->|Hirose DF11, analog| p4
    btn -->|JST SH J2, GPIO| p4
    drv -->|JST SH| hap
    rj45 --> poe
    rj45 <--> eth
    poe -->|10 V| TAB5
    poe --> buck --> ldo
    buck -->|5 V| joy
    eth <-->|SPI| p4
    drv <-->|I2C| p4
    p4 --- c6
    p4 --- lcd
```

All PCB-to-Tab5 signals and the 10 V supply go through the Tab5's 30-pin **M5-Bus** header.

### 5.2 Main parts

| Part | Role |
|---|---|
| **M5Stack Tab5** | Off-the-shelf tablet module: ESP32-P4 processor, 720×1280 touch panel, ESP32-C6 WiFi co-processor, IMU, real-time clock, audio. Runs the firmware |
| **APEM HF44S10** | 3-axis hall-effect joystick (X, Y, twist) with a push button. Square gate, 5 V supply |
| **W5500** | SPI Ethernet controller: the wired link to the chair |
| **Silvertel AG9712-FL** | PoE module: takes 48 V from the network cable and outputs 10 V |
| **TPS82130** | 10 V → 5 V buck converter (joystick and logic) |
| **AP2112K-3.3** | 5 V → 3.3 V regulator (digital logic) |
| **DRV2605L** | Haptic driver for the vibration motor (I2C) |
| **HanRun HR873168AE** | RJ45 jack with magnetics, PoE+ rated (new in v0.2.0) |
| **SMAJ58CA** | Surge protection on the PoE input |

### 5.3 Power

```text
PoE  48 V
└─ AG9712-FL  48 V → 10 V
   ├─ Tab5 (M5-Bus) .............. 10 V
   └─ Buck  10 V → 5 V
      ├─ Joystick ................  5 V
      └─ LDO  5 V → 3.3 V
         └─ Digital logic ........ 3.3 V
```

A jumper option lets the Tab5 supply the 5 V and 3.3 V rails instead. PoE is always required,
because it powers the Tab5.

### 5.4 Connectors

| Ref | Connector | Goes to |
|---|---|---|
| CN2 | Hirose DF11, 12-pin | Joystick: X, Y, twist, button, 5 V |
| J2 | JST SH, 4-pin | **E-stop switch**: pin 2 → GPIO2, pin 4 → GPIO47, pins 1 and 3 ground. Pulled up to 3.3 V; the switch connects to ground |
| J1 | JST SH, 2-pin | Vibration motor |
| U5 | RJ45 | Ethernet + PoE to the chair network |
| H1 | M5-Bus, 30-pin | Tab5 (signals and 10 V) |

### 5.5 Board versions

<img src="img/pcb-pcb-v000-v010-v020.jpg" width="80%">

| Version | Ethernet | Change | How to recognise it |
|---|---|---|---|
| v0.0.0 | No | First batch | Small J1/J2 labels |
| v0.1.0 | Yes | Ethernet + PoE added | Large J1/J2 labels, RJ45 latch faces the PCB |
| v0.2.0 "Pyxis" | Yes | RJ45 jack replaced (old part out of stock); same circuit | "PACE HMI PCB / Pyxis v0.2.0" printed next to JP1; RJ45 latch faces away from the PCB |

v0.1.0 or newer is required. v0.2.0 fits the same panel cutout, but the jack is 0.25 mm
taller and its LEDs have swapped sides.

### 5.6 Manufacturing

- Designed in KiCad. Gerbers, BOM (bill of materials) and placement files are generated for
  JLCPCB, which fabricates and assembles the board. Every part is chosen from JLCPCB stock.
- Only the PoE module is fitted by hand: its pins are trimmed, insulated with tape and
  soldered.
- Bring-up check: flash the firmware, connect the joystick and the Tab5, power the unit from a
  PoE switch, and run the self test; every check must pass.

---

## 6. Firmware architecture

### 6.1 Stack

```mermaid
flowchart TB
    ui["UI screens<br/>(designed in pace-hmi-gui / SquareLine Studio, exported to components/ui)"]
    app["Application (main/)<br/>navigation · drive & seat requests · settings · self test · logging"]
    libs["Libraries<br/>LVGL 9 (graphics) · espp (drivers, RTPS, CDR, OTA) · estop-core (e-stop node) · rammp-rtps (message spec)"]
    idf["ESP-IDF 6.0 + FreeRTOS"]
    hw["ESP32-P4 (Tab5) + PACE HMI PCB"]
    ui --> app --> libs --> idf --> hw
```

| Layer | Contents |
|---|---|
| UI | Screens are designed in a separate repo (`pace-hmi-gui`, SquareLine Studio) and imported as generated C. Not edited by hand in the firmware |
| Application | `main/`: navigation, the drive/seat request logic, settings, self test, log capture, network setup |
| Shared spec | `rammp-rtps` (git submodule): every topic, message type and enum that the joystick, MIB and onboard computer share |
| E-stop | `estop-core`: the same e-stop node code runs on the joystick and the MIB |
| Drivers & comms | `espp` (open-source C++ component library for ESP32): ADC, display, touch, haptics, RTPS, CDR serialization, firmware updates |
| OS | ESP-IDF 6.0 with FreeRTOS |

### 6.2 Tasks (what runs, and how urgently)

```mermaid
flowchart LR
    adc["Stick task<br/>30 Hz · priority 20"]
    rtps["RTPS receive workers ×4<br/>priority 20"]
    estop["E-stop node<br/>10 Hz · priority 21"]
    lvgl["UI task (LVGL)<br/>priority 20 · core 1"]
    btn["Button task<br/>priority 5"]
    net(["Chair network"])
    subj[("UI state<br/>(LVGL subjects)")]

    adc -->|stick| net
    estop <-->|e-stop| net
    net -->|chair status| rtps --> subj
    adc --> subj
    btn --> subj
    subj --> lvgl
```

- **Stick task:** reads the joystick, applies the calibration and dead zones, and publishes on a
  fixed 30 Hz schedule. It never waits for the screen to draw.
- **E-stop node:** highest priority, so busy screens or networking can't delay the heartbeat.
- **RTPS workers:** four receive threads at the same priority as the stick.
- **UI task:** draws the screens. Other tasks never touch widgets directly: they publish values
  into LVGL "subjects" (observer pattern), which the UI task renders. This rule prevents
  cross-task races.

### 6.3 Stick processing

| Step | Detail |
|---|---|
| Sample | ADC (analog-to-digital converter), averaged; X/Y on one ADC unit, twist on another |
| Calibrate | Per-unit centre and travel, measured with CALIBRATE on the Joystick screen and saved to flash |
| Dead zone | X/Y: circular, 10 % of radius at the centre and 5 % at the edge (a corner reads ≈0.71, 0.71, so speed never exceeds 1). Twist: its own dead bands |
| Output | X, Y and twist from −1 to +1, plus buttons, published 30 times a second |
| Fail-safe | A failed read publishes nothing. During an e-stop the stick is sent centred |

### 6.4 Storage and updates

| Flash area (16 MB) | Size | Holds |
|---|---|---|
| Firmware slot A / slot B | 6 MB each | The running image and the next one (updates go to the other slot) |
| Storage (LittleFS file system) | ~2.9 MB | Joystick calibration, settings, WiFi network |
| Core dump | 1 MB | Crash record for debugging |
| NVS, OTA data, PHY | small | System data |

**Firmware updates over Ethernet** (no USB needed once a unit runs v6.0.0-alpha or later):

- A PC tool (`scripts/ota_push.py`) finds units on the network and writes the new image to
  the unused slot.
- The new image keeps itself only after it has run for 20 s with the network up. Otherwise the
  unit goes back to the previous image at the next reset.
- Updates are refused while the chair is driving.
- The joystick, the MIB and the motor controllers use the same update service, so one tool
  reaches all of them.

### 6.5 Built-in self test

54 checks, run from the screen or remotely over the network. Each one reports pass or fail
against limits defined in one file (`main/selftest_spec.h`):

| Group | Examples |
|---|---|
| System | clean reset, CPU clock, uptime |
| Network | link up, IP address, WiFi signal |
| RTPS | MIB link, message period, gaps, loss, round-trip time (median and 99th percentile) |
| Memory | free internal / DMA / external RAM, heap integrity, stack margins |
| Timing | UI render time, UI stalls, stick-loop timing |
| Joystick | rest position, noise, calibration saved, button idle |
| Peripherals | IMU, real-time clock, battery voltage, haptic driver, display, backlight |

---

## 7. Communications

### 7.1 Protocol

- **RTPS** (Real-Time Publish-Subscribe) is the wire protocol underneath DDS and ROS 2. The
  joystick runs it natively (espp's RTPS implementation), so ROS 2 nodes talk to it with no
  bridge.
- Messages are plain C++ structs, serialized as **CDR** (XCDR1), the standard DDS encoding.
- All topics are **best-effort**: a lost message is replaced by the next one rather than
  retried. The MIB resends its state periodically, and the stick goes out 30 times a second.
- The **message spec is shared**: `rammp-rtps` (a public repo) defines every topic, type and
  enum. The joystick, the MIB and the Python test tools build against the same files, and the
  C++ types make a wrong message or value fail at compile time.

### 7.2 Topics

| Topic | Direction | Rate | Carries |
|---|---|---|---|
| `rt/rammp/joystick/xy_twist` | Joystick → MIB, ROS 2 | 30 Hz | Stick X / Y / twist (−1…+1), buttons |
| `rt/estop` | Every node ↔ every node | 10 Hz | Robot-wide e-stop: each node's state, source and reason; the MIB's clear |
| `rt/rammp/drive_command` | Joystick (and onboard computer) → MIB | On request | Drive state asked for (disable, enable, push assist) and profile |
| `rt/rammp/seat_command` | Joystick (and onboard computer) → MIB | Per press | Seat axis N to an absolute target |
| `rt/rammp/mib/status` | MIB → joystick, ROS 2 | 2 Hz | Chair state, profile, seat positions, speed, clock, error text |
| `rt/base/battery_state` | MIB → joystick, ROS 2 | 2 Hz | Battery voltage and percentage (standard ROS 2 type) |
| `rammp/mcb/diagnostics` | MIB → joystick | 2 Hz | Diagnostic readings per actuator |
| `rammp/hmi/*`, `rammp/selftest/report` | Bench PC ↔ joystick | — | Test heartbeat, self-test control and results, brightness |

Topics starting with `rt/` are ROS 2 topics (ROS 2 adds that prefix on the wire), using ROS 2
type names.

### 7.3 Network link

| | Ethernet (default) | WiFi |
|---|---|---|
| Hardware | W5500 on the PCB, SPI | Tab5's ESP32-C6, 2.4 GHz |
| Power | PoE on the same cable | Still needs PoE (or USB) for power |
| Selected in | Internet Settings; applied at the next boot | Same; scan and join on the screen, saved only once it connects |
| Address | DHCP; a changed address is picked up within 2 s | Same |

---

## 8. Performance and validation

| Measurement | Result | Where |
|---|---|---|
| Stick rate to ROS 2 | 30.3 Hz with ROS 2 nodes running | Chair, v6.1.0-alpha |
| Longest stick cycle while 22 ROS 2 containers stopped and started | 36 ms (before the fix: up to 124 ms, with deadman latches) | Chair, v6.1.0-alpha |
| Late stick samples at the MIB during the same test | None | Chair, v6.1.0-alpha |
| Stick cycles over 50 ms | 0 of ~634,000 in 5.8 h | Chair, same fix on espp 1.5.0 |
| Long soak | 58 h, no reboot, crash or memory leak; 49 h of it with 8 extra network participants joining and leaving hourly | Bench vs. MIB emulator, v6.0.0-alpha |
| Recovery after MIB restart | Back within 1 s, 26 of 26 restarts | Bench, v6.0.0-alpha |
| Static RAM use | 136 KB (30.6 % of internal RAM) | Build report, v6.0.0-alpha |

**How it's tested:**

- **Self test** on every unit (§6.5).
- **MIB emulator** (`scripts/rtps_mcb_gui.py` and `rtps_mcb_sim.py`) plays the chair's side on a
  PC: states, refusals, seat, diagnostics, battery, e-stop. This lets the joystick be tested
  without a chair.
- **CI** (continuous integration, GitHub Actions) builds every push and pull request and runs
  static analysis. Publishing a release attaches ready-to-flash images and a one-click
  programmer for Windows, macOS and Linux.
- **Remote screen tool** (`scripts/hmi_ui.py`): screenshots and taps over the network, for
  repeatable UI tests.

---

## 9. Development and tooling

| Need | How |
|---|---|
| Build | ESP-IDF 6.0: `idf.py build flash monitor` (clone with `--recursive` for the shared spec) |
| Flash without a toolchain | Download the programmer from the GitHub release and run it |
| Update over the network | `python scripts/ota_push.py find` / `flash <image>` / `rollback` |
| Play the MIB | `python scripts/rtps_mcb_gui.py` |
| Run the self test from a PC | `python scripts/rtps_selftest.py` (exit 0 = pass) |
| Plot the stick live | `python scripts/rtps_adc_plot.py` |
| Change the UI | Edit in `pace-hmi-gui` (SquareLine Studio), then `import_ui.ps1` |
| Add a seat axis or diagnostics item | One table row in `rammp-rtps`; screens and Python tools pick it up |
| Dependencies | `rammp-rtps` pinned as a submodule; automated bump PRs follow its `main`. ESP-IDF components pinned in `dependencies.lock` |

**Repositories**

| Repo | Contents |
|---|---|
| [pace-hmi-fw](https://github.com/rammp-org/pace-hmi-fw) | Joystick firmware, test tools (public) |
| pace-hmi-pcb | PCB design files, production files, bring-up guide |
| pace-hmi-gui | UI design source (SquareLine Studio) |
| [rammp-rtps](https://github.com/rammp-org/rammp-rtps) | Shared message spec for all RAMMP devices (public) |
| rammp-estop-core | Shared e-stop node used by the joystick and the MIB |

---

## 10. Status and history

### 10.1 Known issues (v6.1.0-alpha)

- If the MIB's e-stop message is delayed by more than 300 ms while it holds a stop, the
  joystick's E-STOP banner can drop and come back. A fix (#49) is not in this release; with
  current espp on both sides such delays should be rare.
- The joystick noise self-test check (30 mV limit) sometimes fails on a healthy stick (up to
  56 mV seen, against a dead zone of about 150 mV).
- The espp 1.5.1 networking update has not yet had a long bench soak (the 58 h soak was on
  1.5.0).
- On the chair, the stick stream and the e-stop heartbeat have been measured under ROS 2 load.
  The v6.0.0-alpha notes list driving, a long ROS 2 soak and the seat with legs as not yet
  tested on the chair.

### 10.2 Firmware releases

| Version | Date | Main change |
|---|---|---|
| v0.0.0-alpha | 2026-08-18 | First test firmware: screen, touch, 3D joystick, RTPS |
| v1.0.0-alpha | 2026-09-02 | Faster frame rate, VSync, boot logo, UI import script |
| v2.0.0-alpha | 2026-09-14 | Standard CDR encoding (any DDS / ROS 2 peer can talk), live diagnostics, settings |
| v2.1.0-alpha | 2026-09-15 | Message spec moved to shared `rammp-rtps`, strictly typed C++20 |
| v3.0.0-alpha | 2026-09-18 | Drive enable/disable and seat control, with the MIB owning the chair |
| v4.0.0-alpha | 2026-09-30 | New UI (spec V2): menu on every screen, stick navigation, saved settings |
| v5.0.0-alpha | 2026-10-30 | Robot-wide e-stop, MIB modes (autonomous, shared, push assist), seat from the stick |
| v6.0.0-alpha | 2026-12-07 | ROS 2 topic names, firmware updates over Ethernet with rollback, WiFi, battery display, 58 h soak |
| v6.1.0-alpha | 2026-12-08 | Fix for the stick running late when ROS 2 processes start or stop; stick task priority raised |

### 10.3 PCB releases

| Version | Date | Main change |
|---|---|---|
| v0.0.0 | — | First batch, no Ethernet (not tracked in git) |
| v0.1.0 | 2026-08-13 | Ethernet + PoE |
| v0.2.0 "Pyxis" | 2026-11-20 | RJ45 jack replaced (old part out of stock), version on silkscreen |

---

## 11. Glossary

| Term | Meaning |
|---|---|
| **HMI** | Human-machine interface: here, the joystick unit (Tab5 + PCB + stick) |
| **RAMMP** | The robotic wheelchair platform this joystick belongs to |
| **PACE** | Name of the HMI hardware/firmware (PACE HMI) and of the chair's motor controllers (PACE RACER) |
| **MIB** | MEBot Interface Board: the chair's motor and drive controller; owns the chair's state and the e-stop latch |
| **MCB** | Older name for the MIB, still used in some screens and topics |
| **Tab5** | M5Stack Tab5: off-the-shelf 5-inch touch tablet module built on the ESP32-P4 |
| **ESP32-P4 / ESP32-C6** | Espressif microcontrollers: the P4 runs the firmware, the C6 provides WiFi |
| **ESP-IDF** | Espressif's official SDK and build system |
| **espp** | Open-source C++ component library for ESP32 (drivers, RTPS, CDR) |
| **LVGL** | Open-source embedded graphics library |
| **ROS 2** | Robot Operating System 2: the software framework on the onboard computer |
| **DDS / RTPS** | Data Distribution Service, the publish/subscribe standard ROS 2 uses; RTPS is its wire protocol |
| **CDR / XCDR1** | Common Data Representation: DDS's binary message encoding |
| **Topic** | A named data stream that nodes publish to and subscribe to |
| **PoE** | Power over Ethernet: power and data on one cable |
| **OTA** | Over-the-air (here, over Ethernet) firmware update |
| **Deadman** | A safety rule: silence counts as "stop" |
| **E-stop** | Emergency stop, shared by every node on the robot |
| **Jetson** | NVIDIA embedded computer running ROS 2 on the chair |
| **LittleFS** | Small flash file system used for settings and calibration |
| **BOM / CPL / Gerber** | PCB production files: bill of materials, component placement, board layers |
