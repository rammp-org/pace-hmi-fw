#!/usr/bin/env python3
"""Virtual chair: the laptop plays the Lift Drive base (and its STEM seat) for the real joystick,
and a browser shows the whole chair in 3D moving with the joystick, live.

What it is for: trying the joystick's ProtoBOB screen end to end with no chair. Every message the
joystick sends is answered the way the base firmware answers it (base_message.hpp Rev D and the
rammp-rtps MibStatus), so the joystick's screens behave as they will on the chair:

  * MibStatus: INITIALIZING for 1 s, then ERROR "BRAKES ON" while the brakes are on, IDLE once
    they are off, ENABLED while driving (with the drive mode as its status text).
  * BaseCommand: RELEASE_BRAKES (0.8 s, as every drive switches on) and ENGAGE_BRAKES (stops
    everything, ends driving).
  * DriveCommand: ENABLE drives only at the HOLO or FWD pose (holonomic / forward drive), and only
    once the stick has been back to centre; DISABLE stops. Profile LOW / NORMAL / HIGH = 50 / 75
    / 100 % of the base's caps (holonomic 0.15 m/s, 15 deg/s; forward 0.25 m/s, 20 deg/s).
  * XYTwist: drives, exactly as drive_kinematics.hpp from_stick maps it. Nothing for 500 ms
    stops the chair.
  * BasePoseCommand: HOLO / FWD / HOME / 4 .. 9 in, run by the BASE FIRMWARE'S OWN POSE CODE:
    virtual_chair/base_sim.exe (base_sim/: BaseController + PoseRunner from prototype-fw
    base_linkage on 8 simulated actuators, the firmware's speeds). So the 3D moves through the
    stages the chair does, in its order and at its pace: HOLO <-> FWD with the middles lifting and
    lowering straight and the wheels coming down first (four always on the ground), FWD <-> HOME
    through HOLO, heights level. Same allowed moves, refusals, 300 ms dead-man, re-plan after a
    stop part way. Without base_sim the 3D falls back to a straight blend (and says so).
  * SeatMoveCommand (base_message.hpp Rev D): run by the BASE FIRMWARE'S OWN SeatRunner and seat
    hooks (seat_runner.hpp, seat_hooks.hpp) in base_sim, on a simulated seat moved by the SEAT
    FIRMWARE'S OWN planner (STEM_V3 level_trajectory.hpp: the straight line, or the route around
    the region's edge, at the seat's speed: 24 deg/s on the fastest pair, 40 deg/s^2). The swivel
    at 20 deg/s, -90 .. +90, with no zero after a power-on (Turn seat refused until Set 0 deg;
    the 1 deg jogs need no zero). 300 ms dead-man, brakes off, driving or not (base Rev L: ENABLE
    does not stop a seat move; DISABLE does). Without base_sim: a straight line at 80 mm/s and no
    swivel zero / jog (and the log says so).

Not simulated: CAN, the drives' own lag behind the seat's plan, the swivel motor's ramp, the
e-stop.

It also gives the joystick its address (a small DHCP server, as the base's own does): the
joystick is a DHCP client and the base is normally its server.

For the VIRTUAL joystick this script is not needed: open virtual_chair/virtual_joystick.html (a
file: the joystick's screens, this chair -- ported -- and the base firmware's pose code all run in
the page). This script and its page (chair3d.html) are for the REAL joystick only.

Setup (Windows, once):
  1. The joystick and the laptop on the PoE switch (the joystick is powered only by PoE): joystick
     in a PoE port, laptop in another port (or an injector: joystick on PoE out, laptop on data in).
  2. The laptop's Ethernet adapter on 192.168.4.1 (PowerShell as administrator; the adapter's
     name is in `Get-NetAdapter`, often "Ethernet"):
         netsh interface ipv4 set address name="Ethernet" static 192.168.4.1 255.255.255.0
     Undo afterwards:  netsh interface ipv4 set address name="Ethernet" dhcp
  3. python scripts\\virtual_chair.py      (allow Python through the firewall when asked, on
     Private AND Public networks: the cable is an unidentified network)
  4. Open http://localhost:8080 , then power the joystick (or unplug / replug its cable).

Uses rtps_host.py / rammp_rtps.py from this folder (the HMI team's RTPS tools), standard library
only. Participant id 14: coexists with the other tools.
"""

from __future__ import annotations

import argparse
import collections
import datetime
import http.server
import json
import math
import os
import re
import socket
import socketserver
import struct
import subprocess
import sys
import threading
import time
import webbrowser

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)

import rammp_rtps as spec  # noqa: E402
import rtps_host  # noqa: E402
import rtps_net  # noqa: E402

# ---------------------------------------------------------------------------------------------
# base_message.hpp Rev C: topics read from the header, so the two cannot drift; enums and wire
# layouts mirror it (each struct IS the wire layout, XCDR1).

BASE_HEADER = spec.find_header(os.path.join("main", "base_message.hpp"))
_DEFINES = dict(re.findall(r'#define\s+RAMMP_(\w+)\s+"([^"]*)"', open(BASE_HEADER, encoding="utf-8").read()))
for _needed in ("TOPIC_JOYSTICK_BASE_POSE_COMMAND", "TOPIC_MIB_BASE_STATUS", "TOPIC_JOYSTICK_BASE_COMMAND",
                "TOPIC_JOYSTICK_SEAT_MOVE_COMMAND", "TOPIC_MIB_SEAT_MOVE_STATUS"):
    if _needed not in _DEFINES:
        sys.exit(f"{BASE_HEADER} has no RAMMP_{_needed}: it predates Rev C (the ProtoBOB messages)")
T = _DEFINES  # T["TOPIC_..."], T["TYPE_..."]

POSE_NONE, POSE_HOLONOMIC, POSE_FORWARD, POSE_HOME, POSE_HEIGHT = range(5)
MODE_NONE, MODE_HOLONOMIC, MODE_FORWARD = range(3)
MOVE_IDLE, MOVE_MOVING, MOVE_REACHED, MOVE_REFUSED, MOVE_STOPPED = range(5)
MOVE_NAMES = ["IDLE", "MOVING", "REACHED", "REFUSED", "STOPPED"]
BRAKES_UNKNOWN, BRAKES_ENGAGED, BRAKES_RELEASING, BRAKES_RELEASED = range(4)
BRAKE_NAMES = ["UNKNOWN", "ENGAGED", "RELEASING", "RELEASED"]
ACTION_NONE, ACTION_RELEASE, ACTION_ENGAGE = range(3)
SEAT_STOP, SEAT_POINT, SEAT_SWIVEL, SEAT_SWIVEL_ZERO, SEAT_SWIVEL_JOG = range(5)  # Rev D
SEAT_KIND_NAMES = ["STOP", "POINT", "SWIVEL", "SWIVEL_ZERO", "SWIVEL_JOG"]
SEAT_POSE_VALID, SWIVEL_VALID, SEAT_PRESENT = 1, 2, 4
ALLOW_HOLO, ALLOW_FWD = 1 << 0, 1 << 1


def allow_height(inches: int) -> int:
    return 1 << (inches - 1)


MSG_BASE_POSE_COMMAND = [("pose", "B"), ("height_in", "B"), ("seq", "B")]
MSG_BASE_STATUS = [("pose", "B"), ("drive_mode", "B"), ("move", "B"), ("target", "B"),
                   ("target_height_in", "B"), ("progress_pct", "B"), ("height_in", "B"),
                   ("allowed", "H"), ("seq", "B"), ("reason", "str"), ("brakes", "B")]
MSG_BASE_COMMAND = [("action", "B"), ("seq", "B")]
MSG_SEAT_MOVE_COMMAND = [("kind", "B"), ("seq", "B"), ("x_mm", "h"), ("y_mm", "h"), ("swivel_ddeg", "h")]
MSG_SEAT_MOVE_STATUS = [("flags", "B"), ("kind", "B"), ("move", "B"), ("progress_pct", "B"),
                        ("x_mm", "h"), ("y_mm", "h"), ("swivel_ddeg", "h"), ("target_x_mm", "h"),
                        ("target_y_mm", "h"), ("target_swivel_ddeg", "h"), ("seq", "B"), ("reason", "str")]

# The seat's route region (STEM_V3/main/operable_region.hpp kVisibility Rev E, 2026-12-07: the
# clearance region), M3 analysis frame, mm. The wire's frame is mm from the CAD home, M3 (66, 208.5).
SEAT_REGION = [
    (-38.4, 368.3), (-39.0, 423.8), (-37.0, 427.2), (-35.0, 460.4), (-27.0, 494.2), (-13.0, 524.4),
    (1.8, 543.0), (25.8, 559.0), (51.7, 567.0), (86.4, 569.0), (97.8, 566.9), (101.0, 560.3),
    (106.6, 556.2), (152.8, 544.8), (190.3, 531.3), (220.4, 516.9), (243.2, 504.4), (246.9, 500.4),
    (268.9, 458.3), (285.0, 406.3), (287.0, 379.2), (289.0, 375.8), (287.0, 321.8), (279.7, 291.0),
    (247.2, 287.0), (208.5, 274.7), (178.1, 260.5), (140.1, 234.8), (109.2, 246.8), (88.2, 251.0),
    (51.8, 251.0), (39.1, 248.9), (5.5, 237.1), (-18.6, 246.8), (-23.0, 253.8), (-33.0, 307.8),
]
SEAT_HOME_M3 = (66.0, 208.5)
# the seat's HOME (StemController::Config::home, M3 (120, 290)) in the wire's frame: the start pose
SEAT_START = (120.0 - 66.0, 290.0 - 208.5)


def seat_point_ok(x: float, y: float) -> bool:
    px, py = x + SEAT_HOME_M3[0], y + SEAT_HOME_M3[1]
    inside = False
    j = len(SEAT_REGION) - 1
    for i in range(len(SEAT_REGION)):
        ax, ay = SEAT_REGION[i]
        bx, by = SEAT_REGION[j]
        if (ay > py) != (by > py) and px < (bx - ax) * (py - ay) / (by - ay) + ax:
            inside = not inside
        j = i
    return inside


# ---------------------------------------------------------------------------------------------
# The base's linkages: the base firmware's own pose code (base_sim)

class BaseSim:
    """base_sim(.exe) (virtual_chair/base_sim/): the base firmware's BaseController + PoseRunner
    (prototype-fw/base_linkage/main, the files the board builds) on 8 simulated actuators at the
    firmware's own profile, in real time, and its SeatRunner on a simulated seat (the seat
    firmware's own planner). Lines in: pose / stop / block / seat / seatstop / seatblock; a JSON
    status line out every 100 ms with the live linkage pose and the seat ('#' lines: the log)."""

    @staticmethod
    def path() -> str:
        if os.name == "nt":
            return os.path.join(HERE, "virtual_chair", "base_sim.exe")
        return os.path.join(HERE, "virtual_chair", "base_sim", "base_sim")  # build.sh's Linux build

    @classmethod
    def start(cls, note) -> "BaseSim | None":
        exe = cls.path()
        if not os.path.isfile(exe):
            note(f"no {exe}: pose moves shown as a straight blend, NOT the chair's stages")
            return None
        try:
            proc = subprocess.Popen([exe], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
                                    text=True, bufsize=1,
                                    creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
        except OSError as exc:
            note(f"base_sim did not start ({exc}): pose moves shown as a straight blend")
            return None
        return cls(proc, note)

    def __init__(self, proc: subprocess.Popen, note) -> None:
        self.proc = proc
        self.note = note
        self.lock = threading.Lock()
        self.status: dict | None = None
        self.alive = True
        self.sent_block: str | None = None
        self.sent_seat_block: str | None = None
        threading.Thread(target=self._read, daemon=True).start()

    def _read(self) -> None:
        for line in self.proc.stdout:
            line = line.strip()
            if not line:
                continue
            if line.startswith("#"):
                self.note("base: " + line[1:])
                continue
            try:
                st = json.loads(line)
            except ValueError:
                continue
            with self.lock:
                self.status = st
        self.alive = False
        self.note("base_sim stopped: pose moves are no longer simulated")

    def send(self, line: str) -> None:
        if not self.alive:
            return
        try:
            self.proc.stdin.write(line + "\n")
            self.proc.stdin.flush()
        except (OSError, ValueError):
            self.alive = False

    def block(self, why: str) -> None:
        """Why a pose move may not start now ("" = it may), as the firmware's runner hook says."""
        if why != self.sent_block:
            self.sent_block = why
            self.send(f"block {why}".rstrip())

    def seat_block(self, why: str) -> None:
        """Why a seat move may not start now ("" = it may): JoystickLogic::seat_blocked."""
        if why != self.sent_seat_block:
            self.sent_seat_block = why
            self.send(f"seatblock {why}".rstrip())

    def get(self) -> dict | None:
        if not self.alive:
            return None
        with self.lock:
            return self.status

    def close(self) -> None:
        self.send("quit")


# ---------------------------------------------------------------------------------------------
# The chair

HOLO_CAPS = (0.15, 15.0)  # m/s, deg/s (DriveController::kHoloCaps)
FWD_CAPS = (0.25, 20.0)   # (kFwdCaps)
PROFILE_SCALE = {0: 0.5, 1: 0.75, 2: 1.0}  # LOW / NORMAL / HIGH (JoystickLogic::profile_scale)
KEEPALIVE_S = 0.3          # dead-man: a move stops 300 ms after the last command
STICK_HOLD_S = 0.5         # DriveController::kHoldTimeout
CENTRED = 0.05             # JoystickLogic::kCentered
REASON_HOLD_S = 10.0       # JoystickLogic::kReasonHold
RELEASE_S = 0.8            # every drive switching on
SEAT_MM_S = 80.0           # without base_sim only (a straight line; the chair's planner is in base_sim)
SWIVEL_DEG_S = 20.0        # seat_swivel.hpp default_speed_dps (2x since 2026-12-04)
SWIVEL_LIMIT = 90.0

POSES = ["holo", "fwd"] + [f"h{i}" for i in range(3, 10)]


def pose_wire(name: str) -> tuple[int, int]:
    """(BasePose, height_in) of a pose name."""
    if name == "holo":
        return POSE_HOLONOMIC, 0
    if name == "fwd":
        return POSE_FORWARD, 0
    inches = int(name[1:])
    return (POSE_HOME if inches == 3 else POSE_HEIGHT), inches


def pose_from_wire(pose: int, height_in: int) -> str | None:
    if pose == POSE_HOLONOMIC:
        return "holo"
    if pose == POSE_FORWARD:
        return "fwd"
    if pose == POSE_HOME:
        return "h3"
    if pose == POSE_HEIGHT and 3 <= height_in <= 9:
        return f"h{height_in}"
    return None


def move_seconds(a: str, b: str) -> float:
    """A rough duration for a whole move (the 3D blends it in a straight line)."""
    if a == b:
        return 0.5
    if "holo" in (a, b) or "fwd" in (a, b):
        return 5.0
    return max(2.0, 1.2 * abs(int(a[1:]) - int(b[1:])))


class Chair:
    """The base (brakes, drive, poses) and the seat, as the firmware runs them. One lock.
    Ported to JavaScript for virtual_joystick.html (virtual_chair/web/chair_local.worker): a change
    to how the chair answers goes in both."""

    def __init__(self) -> None:
        self.lock = threading.RLock()
        self.t0 = time.monotonic()
        self.log: collections.deque = collections.deque(maxlen=40)
        # brakes and drive
        self.brakes = BRAKES_ENGAGED
        self.release_done = 0.0
        self.enabled = False
        self.need_center = False
        self.profile = 1
        self.error = ""
        self.error_at = 0.0
        self.last_base_cmd_seq: int | None = None
        # stick
        self.stick = (0.0, 0.0, 0.0)
        self.button = 0
        self.stick_at = 0.0
        self.stick_times: collections.deque = collections.deque(maxlen=60)
        self.hmi_ip = ""
        self.hmi_at = 0.0
        # motion
        self.world = [0.0, 0.0, 0.0]  # x forward, y left (m), yaw CCW (rad)
        self.vel = [0.0, 0.0, 0.0]    # vx, vy (m/s, body), wz (rad/s)
        # base pose: lerp(pose_from, pose_to, frac)
        self.pose_from = self.pose_to = "h3"
        self.frac = 1.0
        self.pose_move = MOVE_IDLE
        self.pose_target = "h3"
        self.pose_reason = ""
        self.pose_seq: int | None = None
        self.pose_cmd_at = 0.0
        self.pose_moving = False
        # seat
        self.seat = [SEAT_START[0], SEAT_START[1]]
        self.swivel = 0.0
        self.seat_kind = SEAT_POINT
        self.seat_move = MOVE_IDLE
        self.seat_target = [0.0, 0.0]
        self.swivel_target = 0.0
        self.seat_reason = ""
        self.seat_seq: int | None = None
        self.seat_cmd_at = 0.0
        self.seat_moving = False
        self.seat_start: list[float] = [0.0, 0.0, 0.0]  # x, y, swivel where the move began
        self.mib_seq = 0
        self.base_seq = 0
        self.seat_status_seq = 0
        # who drives: the real joystick (RTPS) or the page's virtual one (POST /vjoy)
        self.vjoy_at = -10.0
        self.real_ignored_noted = False
        self.was_virtual = False
        # the base firmware's pose code, when base_sim runs (main() starts it); None = blend
        self.sim: BaseSim | None = None

    # ---- helpers ----
    def now(self) -> float:
        return time.monotonic() - self.t0

    def note(self, line: str) -> None:
        stamp = f"{self.now():7.1f}"
        self.log.append((stamp, line))
        rtps_host.log(f"[chair] {line}")

    def set_error(self, text: str) -> None:
        self.error = text
        self.error_at = self.now()

    def ready(self) -> bool:
        return self.now() > 1.0  # INITIALIZING for the first second, as the base at boot

    VJOY_HOLD_S = 2.0  # the virtual joystick keeps the chair this long after its last message

    def virtual_active(self) -> bool:
        return self.now() - self.vjoy_at < self.VJOY_HOLD_S

    def take_over(self, virtual: bool) -> None:
        """The other joystick takes the chair: driving stops (the brakes stay as they are)."""
        self.stop_all("the other joystick took over")
        if self.enabled:
            self.enabled = False
        self.stick = (0.0, 0.0, 0.0)
        self.hmi_ip = ""
        self.note("virtual joystick (this page) took over: the real joystick is ignored" if virtual
                  else "virtual joystick gone: listening to the real joystick again")

    def sim_status(self) -> dict | None:
        return self.sim.get() if self.sim is not None else None

    def pose_active(self) -> bool:
        st = self.sim_status()
        return bool(st and st.get("active")) if self.sim is not None else self.pose_moving

    def pose_blocked(self) -> str:
        """The firmware's PoseRunner blocked hook (base_linkage main.cpp), from here."""
        if not self.ready():
            return "CAN bus not up"
        if self.brakes != BRAKES_RELEASED:
            return "brakes engaged: Release brakes in the console"
        if self.enabled:
            return "drive mode is on: stop driving first"
        return ""

    def at_pose(self) -> str | None:
        if self.sim is not None:
            st = self.sim_status()
            return st.get("at") if st else "h3"
        return self.pose_to if self.frac >= 1.0 else None

    def drive_mode(self) -> int:
        at = self.at_pose()
        return MODE_HOLONOMIC if at == "holo" else MODE_FORWARD if at == "fwd" else MODE_NONE

    def allowed(self) -> int:
        """BaseStatus.allowed: the presses that can start a move from here."""
        if self.sim is not None:
            st = self.sim_status()
            return int(st.get("allowed", 0)) if st else 0
        def bit(name: str) -> int:
            if name == "holo":
                return ALLOW_HOLO
            if name == "fwd":
                return ALLOW_FWD
            return allow_height(int(name[1:]))
        at = self.at_pose()
        if at is None:  # between two poses: either end
            return bit(self.pose_from) | bit(self.pose_to)
        if at in ("holo", "fwd"):
            return bit("h3")
        if at == "h3":
            return ALLOW_HOLO | ALLOW_FWD | sum(allow_height(i) for i in range(4, 10))
        return sum(allow_height(i) for i in range(3, 10) if f"h{i}" != at)

    def stop_pose(self, why: str) -> None:
        if self.sim is not None:
            self.sim.send(f"stop {why}")  # PoseRunner::stop: a no-op when idle
            return
        if self.pose_moving:
            self.pose_moving = False
            self.pose_move = MOVE_STOPPED
            self.pose_reason = why

    def seat_sim(self) -> dict | None:
        """base_sim's seat (SeatRunner::status + the live pose), or None without base_sim."""
        st = self.sim_status()
        return st.get("seat") if st else None

    def seat_blocked(self) -> str:
        """JoystickLogic::seat_blocked: driving is fine (Rev L)."""
        if not self.ready():
            return "BASE NOT READY"
        if self.brakes != BRAKES_RELEASED:
            return "BRAKES ON"
        return ""

    def stop_seat(self, why: str) -> None:
        if self.sim is not None:
            self.sim.send(f"seatstop {why}")  # SeatRunner::stop: a no-op when idle
            return
        if self.seat_moving:
            self.seat_moving = False
            self.seat_move = MOVE_STOPPED
            self.seat_reason = why

    def stop_all(self, why: str) -> None:
        self.stop_pose(why)
        self.stop_seat(why)
        self.vel = [0.0, 0.0, 0.0]

    # ---- the joystick's messages ----
    def on_twist(self, x: float, y: float, twist: float, buttons: int, sender: str) -> None:
        now = self.now()
        self.stick = (x, y, twist)
        self.button = buttons
        self.stick_at = now
        self.stick_times.append(now)
        if not self.hmi_ip:
            self.note(f"joystick heard ({sender})")
        self.hmi_ip = sender
        self.hmi_at = now
        if self.pose_active() and max(abs(x), abs(y), abs(twist)) >= CENTRED:
            self.stop_pose("stick moved")  # a pose move only: the seat may move while driving
        if self.enabled and self.need_center and max(abs(x), abs(y), abs(twist)) < CENTRED:
            self.need_center = False

    def on_drive_command(self, request: int, profile: int, push_assist: bool) -> None:
        self.hmi_at = self.now()
        self.profile = profile
        name = spec.DRIVE_REQUEST_NAMES.get(request, str(request))
        # every request stops a pose move; a seat move all but ENABLE (base Rev L)
        self.stop_pose("DISABLE" if request == spec.DRIVE_REQUEST_DISABLE else "drive requested")
        if not (request == spec.DRIVE_REQUEST_ENABLE and not push_assist):
            self.stop_seat("DISABLE" if request == spec.DRIVE_REQUEST_DISABLE else "DRIVE REQUESTED")
        if request == spec.DRIVE_REQUEST_DISABLE:
            if self.enabled:
                self.note("DriveCommand DISABLE: driving off (brakes stay as they are)")
            self.enabled = False
            self.vel = [0.0, 0.0, 0.0]
            return
        if request != spec.DRIVE_REQUEST_ENABLE or push_assist:
            self.enabled = False
            self.set_error(f"{name.lower()} is not available on this base")
            self.note(f"DriveCommand {name} refused: {self.error}")
            return
        if self.enabled:
            return
        if not self.ready():
            self.set_error("base not ready (CAN bus)")
        elif self.brakes != BRAKES_RELEASED:
            self.set_error("brakes engaged: Release brakes first")
        elif self.drive_mode() == MODE_NONE:
            self.set_error("not in a driving pose: use HOLO or FWD, then ENABLE")
        else:
            self.enabled = True
            self.need_center = True
            self.error = ""
            self.note(f"DriveCommand ENABLE: driving {'holonomic' if self.drive_mode() == MODE_HOLONOMIC else 'forward'}"
                      f" ({spec.DRIVE_PROFILE_NAMES.get(profile, profile)})")
            return
        self.note(f"DriveCommand ENABLE refused: {self.error}")

    def on_base_command(self, action: int, seq: int) -> None:
        self.hmi_at = self.now()
        if seq == self.last_base_cmd_seq:
            return  # a repeat of the same press (sent 3 times)
        self.last_base_cmd_seq = seq
        if action == ACTION_ENGAGE:
            self.stop_pose("brakes engaged")
            self.stop_seat("BRAKES ENGAGED")
            self.vel = [0.0, 0.0, 0.0]
            self.enabled = False
            self.brakes = BRAKES_ENGAGED
            self.note("BaseCommand ENGAGE_BRAKES: everything stopped, brakes ON")
        elif action == ACTION_RELEASE:
            if not self.ready():
                self.set_error("base not ready (CAN bus)")
                self.note(f"BaseCommand RELEASE_BRAKES refused: {self.error}")
            elif self.brakes == BRAKES_ENGAGED:
                self.brakes = BRAKES_RELEASING
                self.release_done = self.now() + RELEASE_S
                self.note("BaseCommand RELEASE_BRAKES: every drive switching on")

    def on_pose_command(self, pose: int, height_in: int, seq: int) -> None:
        now = self.now()
        self.hmi_at = now
        target = pose_from_wire(pose, height_in)
        if self.sim is not None:  # the firmware's runner decides, logs and moves
            self.sim.block(self.pose_blocked())
            self.sim.send(f"pose {target or 'none'} {seq & 0xFF}")
            if target is not None:
                self.pose_target = target
            return
        if target is None:  # NONE: stop now
            if self.pose_moving:
                self.pose_moving = False
                self.pose_move = MOVE_STOPPED
                self.pose_reason = "released"
                self.note("BasePoseCommand NONE: pose move stopped (button let go)")
            return
        if seq == self.pose_seq and (self.pose_moving or self.pose_move in (MOVE_REACHED, MOVE_REFUSED)):
            self.pose_cmd_at = now  # the same press, held: keep going
            return
        self.pose_seq = seq
        self.pose_target = target
        self.pose_cmd_at = now
        why = ""
        if self.brakes != BRAKES_RELEASED:
            why = "BRAKES ON"
        elif self.enabled:
            why = "DRIVE IS ON"
        elif not self.allowed() & self._bit(target):
            why = "NOT FROM HERE"
        if why:
            self.pose_move = MOVE_REFUSED
            self.pose_reason = why
            self.note(f"BasePoseCommand {target} refused: {why}")
            return
        at = self.at_pose()
        if at is not None:
            self.pose_from, self.pose_to, self.frac = at, target, 0.0
        elif target == self.pose_from:  # back the way it came
            self.pose_from, self.pose_to, self.frac = self.pose_to, self.pose_from, 1.0 - self.frac
        self.pose_moving = True
        self.pose_move = MOVE_MOVING
        self.pose_reason = ""
        self.note(f"BasePoseCommand {target}: moving (resent while it runs)")

    @staticmethod
    def _bit(name: str) -> int:
        if name == "holo":
            return ALLOW_HOLO
        if name == "fwd":
            return ALLOW_FWD
        return allow_height(int(name[1:]))

    def on_seat_command(self, kind: int, seq: int, x_mm: int, y_mm: int, swivel_ddeg: int) -> None:
        now = self.now()
        self.hmi_at = now
        if self.sim is not None:  # the base firmware's SeatRunner (base_sim)
            self.sim.seat_block(self.seat_blocked())
            self.sim.send(f"seat {kind} {seq & 0xFF} {x_mm} {y_mm} {swivel_ddeg}")
            return
        if kind in (SEAT_SWIVEL_ZERO, SEAT_SWIVEL_JOG):
            self.note(f"SeatMoveCommand {SEAT_KIND_NAMES[kind]} ignored: needs base_sim")
            return
        if kind == SEAT_STOP:
            if self.seat_moving:
                self.seat_moving = False
                self.seat_move = MOVE_STOPPED
                self.seat_reason = "released"
                self.note("SeatMoveCommand STOP: seat stopped (GO let go)")
            return
        if seq == self.seat_seq and (self.seat_moving or self.seat_move in (MOVE_REACHED, MOVE_REFUSED)):
            self.seat_cmd_at = now
            return
        self.seat_seq = seq
        self.seat_cmd_at = now
        self.seat_kind = kind
        what = "seat" if kind == SEAT_POINT else "swivel"
        why = ""
        if self.brakes != BRAKES_RELEASED:
            why = "BRAKES ON"
        elif kind == SEAT_POINT and not seat_point_ok(x_mm, y_mm):  # driving is fine (base Rev L)
            why = "OUTSIDE THE SEAT'S RANGE"
        elif kind == SEAT_SWIVEL and abs(swivel_ddeg) > SWIVEL_LIMIT * 10:
            why = "PAST THE SWIVEL LIMIT"
        if kind == SEAT_POINT:
            self.seat_target = [float(x_mm), float(y_mm)]
        else:
            self.swivel_target = swivel_ddeg / 10.0
        if why:
            self.seat_move = MOVE_REFUSED
            self.seat_reason = why
            self.note(f"SeatMoveCommand {what} refused: {why}")
            return
        self.seat_start = [self.seat[0], self.seat[1], self.swivel]
        self.seat_moving = True
        self.seat_move = MOVE_MOVING
        self.seat_reason = ""
        target = (f"({x_mm:+d}, {y_mm:+d}) mm" if kind == SEAT_POINT
                  else f"{abs(swivel_ddeg) / 10:.0f} deg {'L' if swivel_ddeg > 0 else 'R' if swivel_ddeg < 0 else ''}")
        self.note(f"SeatMoveCommand {what} to {target}: moving (resent while it runs)")

    # ---- time ----
    def tick(self, dt: float) -> None:
        now = self.now()
        virtual = self.virtual_active()
        if self.was_virtual and not virtual:
            self.take_over(False)
        self.was_virtual = virtual
        if self.brakes == BRAKES_RELEASING and now >= self.release_done:
            self.brakes = BRAKES_RELEASED
            self.note("brakes OFF: every drive holding")
        if self.error and now - self.error_at > REASON_HOLD_S:
            self.error = ""
        if self.sim is not None:
            self.sim.block(self.pose_blocked())
            self.sim.seat_block(self.seat_blocked())
        # drive
        vx = vy = wz = 0.0
        mode = self.drive_mode()
        if self.enabled and mode == MODE_NONE:  # a pose move cannot start while driving, but be safe
            self.enabled = False
        stick_fresh = now - self.stick_at < STICK_HOLD_S
        if self.enabled and stick_fresh and not self.need_center:
            x, y, tw = (max(-1.0, min(1.0, v)) for v in self.stick)
            r = math.hypot(x, y)
            if r > 1.0:
                x, y = x / r, y / r
            v_cap, w_cap = HOLO_CAPS if mode == MODE_HOLONOMIC else FWD_CAPS
            scale = PROFILE_SCALE.get(self.profile, 0.75)
            v_cap *= scale
            w_cap = math.radians(w_cap * scale)
            if mode == MODE_HOLONOMIC:
                vx, vy, wz = y * v_cap, -x * v_cap, -tw * w_cap
            else:
                vx, wz = y * v_cap, -max(-1.0, min(1.0, x + tw)) * w_cap
        # a short ramp, so the 3D does not jump (the wheels have their own acceleration)
        k = min(1.0, dt / 0.25)
        self.vel = [self.vel[0] + (vx - self.vel[0]) * k, self.vel[1] + (vy - self.vel[1]) * k,
                    self.vel[2] + (wz - self.vel[2]) * k]
        c, s = math.cos(self.world[2]), math.sin(self.world[2])
        self.world[0] += (self.vel[0] * c - self.vel[1] * s) * dt
        self.world[1] += (self.vel[0] * s + self.vel[1] * c) * dt
        self.world[2] += self.vel[2] * dt
        # base pose (the straight blend, without base_sim)
        if self.sim is None and self.pose_moving:
            if now - self.pose_cmd_at > KEEPALIVE_S:
                self.pose_moving = False
                self.pose_move = MOVE_STOPPED
                self.pose_reason = "no command for 300 ms"
                self.note("pose move stopped: no command for 300 ms (released, or the link)")
            else:
                self.frac = min(1.0, self.frac + dt / move_seconds(self.pose_from, self.pose_to))
                if self.frac >= 1.0:
                    self.pose_moving = False
                    self.pose_move = MOVE_REACHED
                    self.note(f"reached {self.pose_to}")
        # seat (the straight line, without base_sim)
        if self.sim is None and self.seat_moving:
            if now - self.seat_cmd_at > KEEPALIVE_S:
                self.seat_moving = False
                self.seat_move = MOVE_STOPPED
                self.seat_reason = "no command for 300 ms"
                self.note("seat move stopped: no command for 300 ms (released, or the link)")
            elif self.seat_kind == SEAT_POINT:
                dx, dy = self.seat_target[0] - self.seat[0], self.seat_target[1] - self.seat[1]
                d = math.hypot(dx, dy)
                step = SEAT_MM_S * dt
                if d <= step:
                    self.seat = list(self.seat_target)
                    self.seat_moving = False
                    self.seat_move = MOVE_REACHED
                    self.note("seat reached its target")
                else:
                    self.seat[0] += dx / d * step
                    self.seat[1] += dy / d * step
            else:
                d = self.swivel_target - self.swivel
                step = SWIVEL_DEG_S * dt
                if abs(d) <= step:
                    self.swivel = self.swivel_target
                    self.seat_moving = False
                    self.seat_move = MOVE_REACHED
                    self.note("swivel reached its target")
                else:
                    self.swivel += math.copysign(step, d)

    def seat_progress(self) -> int:
        if self.seat_move == MOVE_REACHED:
            return 100
        if self.seat_kind == SEAT_POINT:
            total = math.hypot(self.seat_target[0] - self.seat_start[0], self.seat_target[1] - self.seat_start[1])
            left = math.hypot(self.seat_target[0] - self.seat[0], self.seat_target[1] - self.seat[1])
        else:
            total = abs(self.swivel_target - self.seat_start[2])
            left = abs(self.swivel_target - self.swivel)
        return int(round(100 * (1 - left / total))) if total > 1e-6 else 100

    # ---- what goes out ----
    def mib_fields(self) -> dict:
        if not self.ready():
            state, text = spec.MIB_SYSTEM_STATE_INITIALIZING, ""
        elif self.enabled:
            state = spec.MIB_SYSTEM_STATE_ENABLED
            text = "Holonomic" if self.drive_mode() == MODE_HOLONOMIC else "Forward drive"
        elif self.brakes != BRAKES_RELEASED:
            state, text = spec.MIB_SYSTEM_STATE_ERROR, "BRAKES ON"
        else:
            state, text = spec.MIB_SYSTEM_STATE_IDLE, ""
        reason = self.error
        if not reason and state == spec.MIB_SYSTEM_STATE_ERROR:
            reason = "brakes engaged: hold the stick forward (ProtoBOB) or Release brakes in the console"
        return {"state": state, "profile": self.profile, "speed": math.hypot(self.vel[0], self.vel[1]),
                "status_text": text, "error_message": reason or "No error",
                "error_footer": "Fix it, then enable driving again" if reason else ""}

    def mib_status(self) -> bytes:
        f = self.mib_fields()
        self.mib_seq = (self.mib_seq + 1) & 0xFF
        return spec.pack_mib_status(f["state"], f["profile"], (0.0, 0.0, 0.0, 0.0), self.mib_seq, f["speed"],
                                    f["status_text"], f["error_message"], f["error_footer"],
                                    clock=datetime.datetime.now())

    def base_fields(self) -> list:
        """BaseStatus, in MSG_BASE_STATUS order (seq: the last one sent)."""
        if self.sim is not None:
            st = self.sim_status() or {}
            at = st.get("at")
            pose, _ = pose_wire(at) if at else (POSE_NONE, 0)
            tname = st.get("target") or self.pose_target
            tpose, theight = pose_wire(tname)
            move = int(st.get("move", MOVE_IDLE))
            return [pose, self.drive_mode(), move, tpose, theight if tpose in (POSE_HOME, POSE_HEIGHT) else 0,
                    int(st.get("pct", 0)), int(st.get("height", 0)), int(st.get("allowed", 0)), self.base_seq,
                    st.get("reason", "") if move in (MOVE_REFUSED, MOVE_STOPPED) else "", self.brakes]
        at = self.at_pose()
        pose, height = pose_wire(at) if at else (POSE_NONE, 0)
        level_in = int(at[1:]) if at and at[1:].isdigit() else 0
        tpose, theight = pose_wire(self.pose_target)
        pct = 100 if self.pose_move == MOVE_REACHED else int(round(self.frac * 100)) if self.pose_moving else 0
        return [pose, self.drive_mode(), self.pose_move, tpose, theight if tpose in (POSE_HOME, POSE_HEIGHT) else 0,
                pct, level_in, self.allowed(), self.base_seq,
                self.pose_reason if self.pose_move in (MOVE_REFUSED, MOVE_STOPPED) else "", self.brakes]

    def base_status(self) -> bytes:
        self.base_seq = (self.base_seq + 1) & 0xFF
        return spec.encode(MSG_BASE_STATUS, *self.base_fields())

    def seat_fields(self) -> list:
        """SeatMoveStatus, in MSG_SEAT_MOVE_STATUS order (seq: the last one sent)."""
        if self.sim is not None:  # SeatRunner::status()
            q = self.seat_sim() or {}
            return [int(q.get("flags", 0)), int(q.get("kind", 0)), int(q.get("move", MOVE_IDLE)), int(q.get("pct", 0)),
                    int(q.get("x", 0)), int(q.get("y", 0)), int(q.get("sw", 0)), int(q.get("tx", 0)), int(q.get("ty", 0)),
                    int(q.get("tsw", 0)), self.seat_status_seq, q.get("reason", "")]
        return [SEAT_PRESENT | SEAT_POSE_VALID | SWIVEL_VALID, self.seat_kind, self.seat_move,
                self.seat_progress() if self.seat_move in (MOVE_MOVING, MOVE_REACHED) else 0,
                int(round(self.seat[0])), int(round(self.seat[1])), int(round(self.swivel * 10)),
                int(round(self.seat_target[0])), int(round(self.seat_target[1])),
                int(round(self.swivel_target * 10)), self.seat_status_seq,
                self.seat_reason if self.seat_move in (MOVE_REFUSED, MOVE_STOPPED) else ""]

    def seat_status(self) -> bytes:
        self.seat_status_seq = (self.seat_status_seq + 1) & 0xFF
        return spec.encode(MSG_SEAT_MOVE_STATUS, *self.seat_fields())

    def base_snapshot(self) -> dict:
        if self.sim is not None:
            st = self.sim_status() or {}
            at = st.get("at")
            return {"pose": st.get("pose"), "at": at, "from": at or "h3", "to": at or "h3", "frac": 1,
                    "move": MOVE_NAMES[int(st.get("move", MOVE_IDLE))], "target": st.get("target") or self.pose_target,
                    "reason": st.get("reason", ""), "pct": int(st.get("pct", 0)), "sim": True}
        return {"from": self.pose_from, "to": self.pose_to, "frac": round(self.frac, 4),
                "move": MOVE_NAMES[self.pose_move], "target": self.pose_target, "reason": self.pose_reason,
                "pct": 100 if self.pose_move == MOVE_REACHED else int(round(self.frac * 100)), "sim": False}

    def seat_snapshot(self) -> dict:
        """The 3D: where the seat is now (live) and the last request's state."""
        if self.sim is not None:
            q = self.seat_sim()
            if not q:
                return {"x": SEAT_START[0], "y": SEAT_START[1], "sw": 0.0, "move": "IDLE", "kind": "POINT", "pct": 0,
                        "reason": "", "zeroed": False}
            kind = int(q.get("kind", 0))
            return {"x": q.get("lx", q.get("x", 0)), "y": q.get("ly", q.get("y", 0)), "sw": q.get("lsw", q.get("sw", 0) / 10),
                    "move": MOVE_NAMES[int(q.get("move", MOVE_IDLE))], "pct": int(q.get("pct", 0)),
                    "kind": SEAT_KIND_NAMES[kind] if 0 <= kind < len(SEAT_KIND_NAMES) else str(kind),
                    "reason": q.get("reason", ""), "zeroed": bool(q.get("zeroed"))}
        return {"x": round(self.seat[0], 1), "y": round(self.seat[1], 1), "sw": round(self.swivel, 2),
                "move": MOVE_NAMES[self.seat_move], "kind": "SWIVEL" if self.seat_kind == SEAT_SWIVEL else "POINT",
                "pct": self.seat_progress() if self.seat_move in (MOVE_MOVING, MOVE_REACHED) else 0,
                "reason": self.seat_reason}

    def snapshot(self) -> dict:
        """The 3D page's frame."""
        now = self.now()
        recent = [t for t in self.stick_times if now - t < 2.0]
        rate = len(recent) / 2.0
        heard = bool(self.hmi_ip) and now - self.hmi_at < 2.0
        if not self.ready():
            mib = "INITIALIZING"
        else:
            mib = "ENABLED" if self.enabled else "ERROR" if self.brakes != BRAKES_RELEASED else "IDLE"
        return {
            "t": round(now, 3),
            "hmi": {"heard": heard, "ip": self.hmi_ip, "rate": rate},
            "source": "virtual" if self.virtual_active() else "real",
            "stick": [round(v, 3) for v in self.stick] if now - self.stick_at < 1.0 else [0, 0, 0],
            "button": self.button,
            "brakes": BRAKE_NAMES[self.brakes],
            "mib": mib,
            "enabled": self.enabled,
            "stick_waits": self.enabled and self.need_center,
            "mode": ["NONE", "HOLONOMIC", "FORWARD"][self.drive_mode()],
            "profile": spec.DRIVE_PROFILE_NAMES.get(self.profile, str(self.profile)),
            "speed": round(math.hypot(self.vel[0], self.vel[1]), 3),
            "world": [round(self.world[0], 4), round(self.world[1], 4), round(self.world[2], 5)],
            "base": self.base_snapshot(),
            "seat": self.seat_snapshot(),
            "reason": self.error,
            "log": list(self.log)[-14:],
        }


# ---------------------------------------------------------------------------------------------
# RTPS: the base's endpoints

class VirtualBase(rtps_host.RtpsHostHarness):
    """Writer 0 = MibStatus (harness's own), reader 0 = XYTwist; the rest appended here."""

    def __init__(self, args: argparse.Namespace, chair: Chair) -> None:
        super().__init__(args)
        self.chair = chair
        for topic, type_name in ((spec.ROS_TOPIC_DRIVE_COMMAND, spec.ROS_TYPE_DRIVE_COMMAND),
                                 (T["TOPIC_JOYSTICK_BASE_POSE_COMMAND"], T["TYPE_BASE_POSE_COMMAND"]),
                                 (T["TOPIC_JOYSTICK_BASE_COMMAND"], T["TYPE_BASE_COMMAND"]),
                                 (T["TOPIC_JOYSTICK_SEAT_MOVE_COMMAND"], T["TYPE_SEAT_MOVE_COMMAND"])):
            self.local_readers.append(rtps_host.ReaderConfig(topic_name=topic, type_name=type_name, reliable=False,
                                                             entity_index=len(self.local_readers)))
        self.base_writer = rtps_host.WriterConfig(topic_name=T["TOPIC_MIB_BASE_STATUS"], type_name=T["TYPE_BASE_STATUS"],
                                                  reliable=False, entity_index=len(self.local_writers))
        self.local_writers.append(self.base_writer)
        self.seat_writer = rtps_host.WriterConfig(topic_name=T["TOPIC_MIB_SEAT_MOVE_STATUS"],
                                                  type_name=T["TYPE_SEAT_MOVE_STATUS"], reliable=False,
                                                  entity_index=len(self.local_writers))
        self.local_writers.append(self.seat_writer)
        self.announced = -1

    def _send(self, writer: rtps_host.WriterConfig, payload: bytes) -> int:
        message = self.build_data_message(writer, payload)
        targets = self._build_user_targets(writer)
        for target in targets:
            self.send_user_datagram(message, target)
        return len(targets)

    def publish_now(self) -> None:
        try:
            with self.chair.lock:
                mib, base, seat = self.chair.mib_status(), self.chair.base_status(), self.chair.seat_status()
        except Exception as exc:  # a bug here must not take the base off the link
            rtps_host.log(f"[base] status not built: {exc!r}")
            return
        n = self._send(self.local_writers[0], mib)
        self._send(self.base_writer, base)
        self._send(self.seat_writer, seat)
        if n != self.announced:
            self.announced = n
            rtps_host.log(f"[base] MibStatus going to {n} subscriber(s)" if n else
                          "[base] no subscriber yet: waiting for the joystick's discovery")

    def handle_user_packet(self, packet: bytes, sender_ip: str, sender_port: int) -> None:
        try:
            self._handle(packet, sender_ip)
        except Exception as exc:  # the same: log it, stay on the link
            rtps_host.log(f"[base] message not handled: {exc!r}")

    def _handle(self, packet: bytes, sender_ip: str) -> None:
        for guid_prefix, writer_id, payload, reader_id in rtps_host.parse_rtps_data_messages(packet):
            topic = self.topic_for_sample(guid_prefix, writer_id, reader_id)
            with self.chair.lock:
                if self.chair.virtual_active():
                    if not self.chair.real_ignored_noted:
                        self.chair.real_ignored_noted = True
                        self.chair.note(f"real joystick ({sender_ip}) ignored: the virtual joystick has the chair")
                    continue
                self.chair.real_ignored_noted = False
                if topic == spec.ROS_TOPIC_JOYSTICK_XY_TWIST:
                    s = spec.unpack_xy_twist(payload)
                    if s is not None:
                        self.chair.on_twist(s[0], s[1], s[2], s[3], sender_ip)
                elif topic == spec.ROS_TOPIC_DRIVE_COMMAND:
                    c = spec.unpack_drive_command(payload)
                    if c is not None:
                        self.chair.on_drive_command(*c)
                elif topic == T["TOPIC_JOYSTICK_BASE_POSE_COMMAND"]:
                    c = spec.decode(MSG_BASE_POSE_COMMAND, payload)
                    if c is not None:
                        self.chair.on_pose_command(*c)
                elif topic == T["TOPIC_JOYSTICK_BASE_COMMAND"]:
                    c = spec.decode(MSG_BASE_COMMAND, payload)
                    if c is not None:
                        self.chair.on_base_command(*c)
                elif topic == T["TOPIC_JOYSTICK_SEAT_MOVE_COMMAND"]:
                    c = spec.decode(MSG_SEAT_MOVE_COMMAND, payload)
                    if c is not None:
                        self.chair.on_seat_command(*c)


def harness_args(ip: str) -> argparse.Namespace:
    return argparse.Namespace(
        node_name="virtual_chair", domain_id=0, participant_id=14, bind_address=ip, advertised_address=ip,
        multicast_interface=ip, multicast_group="239.255.0.1", enclave="/",
        subscribe_topic=[spec.ROS_TOPIC_JOYSTICK_XY_TWIST], subscribe_type_name=spec.ROS_TYPE_XY_TWIST,
        publish_topic=spec.ROS_TOPIC_MIB_STATUS, publish_value=0, publish_interval=0.1, echo_received=False,
        reliable=False, type_name=spec.ROS_TYPE_MIB_STATUS, announce_period=1.0, duration=0.0,
        trace_packets=False, peer=None, peer_participant_ids=[0, 1, 2, 3])


# ---------------------------------------------------------------------------------------------
# DHCP: the joystick's address, as the base's own server gives it

DHCP_MAGIC = b"\x63\x82\x53\x63"


def dhcp_server(server_ip: str, stop: threading.Event) -> None:
    net = server_ip.rsplit(".", 1)[0]
    leases: dict[bytes, str] = {}
    next_host = [100]
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    sock.setsockopt(socket.SOL_SOCKET, socket.SO_BROADCAST, 1)
    try:
        sock.bind(("", 67))
    except OSError as exc:
        rtps_host.log(f"[dhcp] cannot listen on port 67 ({exc}): the joystick will not get an address from"
                      " this laptop. Is another DHCP server running? (--no-dhcp to skip)")
        return
    sock.settimeout(0.5)
    rtps_host.log(f"[dhcp] serving {net}.100+ (this laptop is {server_ip})")
    while not stop.is_set():
        try:
            data, _ = sock.recvfrom(1500)
        except socket.timeout:
            continue
        except OSError:
            continue
        if len(data) < 240 or data[0] != 1 or data[236:240] != DHCP_MAGIC:
            continue
        xid, flags, chaddr = data[4:8], data[10:12], data[28:44]
        mac = chaddr[:6]
        opts, i, msg_type = {}, 240, None
        while i < len(data) and data[i] != 255:
            if data[i] == 0:
                i += 1
                continue
            code, length = data[i], data[i + 1]
            opts[code] = data[i + 2:i + 2 + length]
            i += 2 + length
        if 53 in opts:
            msg_type = opts[53][0]
        if msg_type not in (1, 3):  # DISCOVER, REQUEST
            continue
        if mac not in leases:
            leases[mac] = f"{net}.{next_host[0]}"
            next_host[0] = next_host[0] + 1 if next_host[0] < 250 else 100
        ip = leases[mac]
        if msg_type == 3 and 50 in opts and socket.inet_ntoa(opts[50]) != ip:
            reply_type = 6  # NAK: it asked for an address this server did not give
        else:
            reply_type = 2 if msg_type == 1 else 5  # OFFER / ACK
        reply = bytearray(240)
        reply[0:4] = b"\x02\x01\x06\x00"
        reply[4:8] = xid
        reply[10:12] = flags
        if reply_type != 6:
            reply[16:20] = socket.inet_aton(ip)
        reply[20:24] = socket.inet_aton(server_ip)
        reply[28:44] = chaddr
        reply[236:240] = DHCP_MAGIC
        options = bytes([53, 1, reply_type]) + bytes([54, 4]) + socket.inet_aton(server_ip)
        if reply_type != 6:
            options += bytes([51, 4]) + struct.pack(">I", 24 * 3600)
            options += bytes([1, 4]) + socket.inet_aton("255.255.255.0")
            options += bytes([3, 4]) + socket.inet_aton(server_ip)
        reply += options + b"\xff"
        try:
            sock.sendto(bytes(reply), (f"{net}.255", 68))
        except OSError as exc:
            rtps_host.log(f"[dhcp] reply failed: {exc}")
            continue
        names = {2: "OFFER", 5: "ACK", 6: "NAK"}
        rtps_host.log(f"[dhcp] {names[reply_type]} {ip} to {mac.hex(':')}")


# ---------------------------------------------------------------------------------------------
# HTTP: the 3D page and its feed

def http_server(chair: Chair, port: int, page: str) -> socketserver.TCPServer:

    class Handler(http.server.BaseHTTPRequestHandler):
        def log_message(self, *a) -> None:  # quiet
            pass

        def _reply(self, code: int, ctype: str, body: bytes) -> None:
            self.send_response(code)
            self.send_header("Content-Type", ctype)
            self.send_header("Content-Length", str(len(body)))
            self.send_header("Cache-Control", "no-store")
            self.end_headers()
            self.wfile.write(body)

        def do_GET(self) -> None:  # noqa: N802
            if self.path.split("?")[0] in ("/", "/index.html", "/chair3d.html"):
                try:
                    body = open(page, "rb").read()
                except OSError:
                    self.send_error(404, f"{page} not found")
                    return
                self.send_response(200)
                self.send_header("Content-Type", "text/html; charset=utf-8")
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)
                return
            if self.path.split("?")[0] == "/favicon.ico":
                self._reply(204, "image/x-icon", b"")
                return
            if self.path.split("?")[0] == "/events":
                self.send_response(200)
                self.send_header("Content-Type", "text/event-stream")
                self.send_header("Cache-Control", "no-cache")
                self.end_headers()
                try:
                    while True:
                        with chair.lock:
                            frame = chair.snapshot()
                        self.wfile.write(b"data: " + json.dumps(frame).encode() + b"\n\n")
                        self.wfile.flush()
                        time.sleep(0.04)
                except (BrokenPipeError, ConnectionResetError, ConnectionAbortedError, OSError):
                    return
            self.send_error(404)

    class Server(socketserver.ThreadingMixIn, http.server.HTTPServer):
        daemon_threads = True
        allow_reuse_address = True

    server = Server(("127.0.0.1", port), Handler)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    return server


# ---------------------------------------------------------------------------------------------

def pick_address(wanted: str | None) -> str | None:
    """The laptop's address on the joystick cable: --ip, else one on 192.168.4.x."""
    adapters = rtps_net.list_adapters()
    if wanted:
        return wanted
    for a in adapters:
        if a.ip.startswith("192.168.4."):
            return a.ip
    return None


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0], formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--ip", help="this laptop's address on the joystick cable (default: the one on 192.168.4.x)")
    ap.add_argument("--port", type=int, default=8080, help="the 3D page's port (default 8080)")
    ap.add_argument("--no-dhcp", action="store_true", help="do not give the joystick its address")
    ap.add_argument("--no-browser", action="store_true", help="do not open the 3D page")
    ap.add_argument("--page", default=os.path.join(HERE, "virtual_chair", "chair3d.html"), help="the 3D page")
    ap.add_argument("--list-interfaces", action="store_true", help="list this laptop's adapters and stop")
    args = ap.parse_args()
    if args.list_interfaces:
        for a in rtps_net.list_adapters():
            print(a.label())
        return 0
    ip = pick_address(args.ip)
    if ip is None:
        print("No adapter on 192.168.4.x: the real joystick cannot reach this laptop. Put the laptop's\n"
              "Ethernet adapter (on the PoE switch) on 192.168.4.1 -- PowerShell as administrator:\n"
              "  netsh interface ipv4 set address name=\"Ethernet\" static 192.168.4.1 255.255.255.0\n"
              "(the adapter's name is in Get-NetAdapter) -- or pass --ip. Adapters now:")
        for a in rtps_net.list_adapters():
            print("  " + a.label())
        print("For the VIRTUAL joystick you do not need this script: open\n"
              f"  {os.path.join(HERE, 'virtual_chair', 'virtual_joystick.html')}")
        return 1
    chair = Chair()
    chair.sim = BaseSim.start(chair.note)
    stop = threading.Event()
    if ip is not None and not args.no_dhcp:
        threading.Thread(target=dhcp_server, args=(ip, stop), daemon=True).start()

    def run_chair() -> None:
        last = time.monotonic()
        while not stop.is_set():
            time.sleep(0.02)
            now = time.monotonic()
            try:
                with chair.lock:
                    chair.tick(min(0.1, now - last))
            except Exception as exc:
                rtps_host.log(f"[chair] tick failed: {exc!r}")
            last = now
    threading.Thread(target=run_chair, daemon=True).start()
    server = http_server(chair, args.port, args.page)
    url = f"http://localhost:{args.port}"
    print(f"\nVirtual chair on {ip}. 3D page: {url}\nCtrl+C to stop.\n")
    if not args.no_browser:
        threading.Timer(1.0, lambda: webbrowser.open(url)).start()
    try:
        VirtualBase(harness_args(ip), chair).run()
    except KeyboardInterrupt:
        pass
    finally:
        stop.set()
        server.shutdown()
        if chair.sim is not None:
            chair.sim.close()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
