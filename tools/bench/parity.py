#!/usr/bin/env python3
"""Does the refactored HMI behave like the reference one? Run both, compare.

    parity.py run --host 192.168.4.2 --bind 192.168.4.200 --out ref-1    # reference image
    parity.py run --host 192.168.4.2 --bind 192.168.4.200 --out new-1    # refactored image
    parity.py compare ref-1 new-1                                        # exit 0 = the same
    parity.py selftest                                                   # no board

`run` plays the MIB (scripts/rtps_mcb_sim.py, in this process), drives the screen and the
stick through the remote UI (a ci/sdkconfig.bench image), and records what the HMI sends.
Each scenario writes <out>/<name>.json with three parts:
  exact    must be equal: message sequences, stick values, screens
  timing   ms, equal within TIMING_TOLERANCE_MS: request, stop and screen-change delays
  periods  ms, equal within PERIOD_TOLERANCE: how often the streams go out
and screenshots, compared pixel for pixel below the top bar.

SAFETY: `run` commands motion. It refuses to start while another MIB is on the network.
"""

from __future__ import annotations

import argparse
import datetime
import json
import math
import pathlib
import statistics
import sys
import threading
import time
import types

ROOT = pathlib.Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "scripts"))

import hmi_ui  # noqa: E402
import rtps_host  # noqa: E402
import rtps_mcb_sim as sim  # noqa: E402

spec = sim.spec

TIMING_TOLERANCE_MS = 150.0  # one MIB status period is 500, one screen poll 40
PERIOD_TOLERANCE = 0.05
TOP_BAR_PX = 60  # clock, link and battery
FIXED_CLOCK = datetime.datetime(2026, 1, 1, 12, 0, 0)
STREAMS = {spec.ROS_TOPIC_JOYSTICK_XY_TWIST: "stick", spec.ROS_TOPIC_ESTOP: "estop",
           spec.TOPIC_HMI_COUNTER: "counter"}


def decode(topic: str, payload: bytes):
    """A message as plain data, without the fields that count or tell the time."""
    if topic in (spec.ROS_TOPIC_JOYSTICK_XY_TWIST, *sim.SEAT_STICK_TOPICS):
        v = spec.unpack_xy_twist(payload)
        return None if v is None else [round(x, 4) for x in v[:3]] + [int(v[3])]
    if topic == spec.ROS_TOPIC_DRIVE_COMMAND:
        v = spec.unpack_drive_command(payload)
        return None if v is None else [int(v[0]), int(v[1]), bool(v[2])]
    if topic in (spec.ROS_TOPIC_SEAT_COMMAND, spec.TOPIC_JOYSTICK_SEAT_COMMAND):
        v = spec.unpack_seat_command(payload)
        return None if v is None else [v[0], round(v[1], 4)]
    if topic == spec.TOPIC_JOYSTICK_MOTOR_JOG:
        v = spec.unpack_motor_jog(payload)
        return None if v is None else list(v)
    if topic == spec.ROS_TOPIC_ESTOP:
        v = spec.unpack_estop(payload)
        if v is None:
            return None
        return {k: x for k, x in v._asdict().items()
                if isinstance(x, (str, bool)) and k != "clear_target"}
    return len(payload)


class Bench(sim.SystemStatePublisher):
    """The simulated MIB, keeping every message the HMI sends and showing a still picture."""

    def __init__(self, args) -> None:
        super().__init__(args)
        self.events: list[tuple[float, str, object]] = []

    def step_speed(self, _dt: float = 0.0) -> None:
        pass  # a speed that follows the stick would change every screenshot

    def publish_diagnostics(self) -> None:
        self.diagnostics_values = [[300 + i.id, 150, 450] for i in spec.DIAGNOSTICS]
        self._send_on(self._diagnostics_writer,
                      spec.pack_diagnostics(self.diagnostics_values, self.diagnostics_seq))
        self.diagnostics_seq = (self.diagnostics_seq + 1) & 0xFF

    def handle_user_packet(self, packet: bytes, sender_ip: str, sender_port: int) -> None:
        now = time.monotonic()
        for prefix, writer, payload, reader in rtps_host.parse_rtps_data_messages(packet):
            topic = self.topic_for_sample(prefix, writer, reader)
            if topic is not None:
                self.events.append((now, topic, decode(topic, payload)))
        super().handle_user_packet(packet, sender_ip, sender_port)


class Stick(threading.Thread):
    """Holds a stick position over a remote UI connection shared with the scenario."""

    def __init__(self, rig: "Rig") -> None:
        super().__init__(daemon=True)
        self.rig, self.mv, self.worst_gap, self.last = rig, None, 0.0, None
        self.centred = True

    def run(self) -> None:
        while True:
            mv = self.mv
            if mv is not None:
                self.rig.ui("STICK {} {} {}".format(*mv))
                now = time.monotonic()
                # Centred, a gap does no harm: the real stick is at rest too.
                if self.last is not None and not self.centred:
                    self.worst_gap = max(self.worst_gap, now - self.last)
                self.last = now
            else:
                self.last = None
            time.sleep(0.1)


class Rig:
    def __init__(self, a) -> None:
        self.a, self.lock, self.cal = a, threading.Lock(), json.loads(a.cal)
        self.out = pathlib.Path(a.out)
        self.out.mkdir(parents=True, exist_ok=False)
        cli = argparse.Namespace(
            node_name="mcb_sim", domain_id=0, participant_id=13, bind_address=a.bind,
            advertised_address=a.bind, multicast_interface=a.bind, multicast_group="239.255.0.1",
            peer=[a.host], peer_participant_ids=[0, 1, 2, 3], trace_packets=False,
            period=spec.MIB_STATUS_PERIOD_MS / 1000, battery="63,25.1")
        clock = types.SimpleNamespace(datetime=types.SimpleNamespace(now=lambda: FIXED_CLOCK))
        sim.datetime = clock
        self.mib = Bench(sim.build_harness_args(cli))
        threading.Thread(target=self.mib.run, daemon=True).start()
        self.hmi = hmi_ui.Hmi(a.host)
        self.stick = Stick(self)
        self.stick.start()

    # --- the HMI ---------------------------------------------------------------------
    def ui(self, text: str) -> str:
        with self.lock:
            reply = self.hmi.command(text)
        if not reply.startswith("OK"):
            raise RuntimeError(f"{text}: {reply}")
        return reply[3:]

    def screen(self) -> str:
        return self.ui("SCREEN")

    def shot(self, name: str) -> str:
        with self.lock:
            w, h, px = self.hmi.shot()
        hmi_ui.write_png(self.out / f"{name}.png", w, h, px)
        return name

    def hold_stick(self, h: float, v: float, t: float) -> None:
        """Position per axis, -1..1: right, forward and clockwise are +. Forward reads low."""
        def mv(axis, x):
            low, mid, high = self.cal[axis]
            return round(mid + x * ((high - mid) if x >= 0 else (mid - low)))
        self.stick.mv = (mv("h", h), mv("v", -v), mv("t", t))
        self.stick.centred = not (h or v or t)

    def let_go(self) -> None:
        self.hold_stick(0, 0, 0)

    # --- waiting and reading ------------------------------------------------------------
    def until(self, what: str, test, timeout: float = 6.0) -> float:
        t0 = time.monotonic()
        while time.monotonic() - t0 < timeout:
            if test():
                return time.monotonic()
            time.sleep(0.02)
        raise TimeoutError(f"{what}: not within {timeout} s (screen {self.screen()})")

    def since(self, t0: float, *topics: str):
        return [e for e in list(self.mib.events) if e[0] >= t0 and (not topics or e[1] in topics)]

    def sticks(self, t0: float):
        return [e[2] for e in self.since(t0, spec.ROS_TOPIC_JOYSTICK_XY_TWIST)]

    def requests(self, t0: float):
        """What the HMI asked for since t0, in order, streams left out."""
        return [[e[1], e[2]] for e in self.since(t0) if e[1] not in STREAMS
                and e[1] not in sim.SEAT_STICK_TOPICS]

    def moving(self) -> bool:
        e = self.since(time.monotonic() - 0.2, spec.ROS_TOPIC_JOYSTICK_XY_TWIST)
        return bool(e) and any(e[-1][2][:3])

    def rest(self) -> None:
        """The state every scenario starts from: MIB idle and willing, HMI Locked, stick centred."""
        m = self.mib
        self.let_go()
        self.ui("BTN 0")
        self.ui("KEY NONE")
        m.paused = m.refuse_drive = m.refuse_stop = m.estop_silent = False
        m.status_text = m.error_message = m.error_footer = ""
        m.profile = m.requested_profile = spec.DRIVE_PROFILE_NORMAL
        m.seat_values = [(a.min_value + a.max_value) // 2 for a in spec.SEAT_AXES]
        m.system_state = spec.MIB_SYSTEM_STATE_IDLE
        for _ in range(10):  # refused until the HMI has been heard, and while it holds the latch
            if not m.estop.latched:
                break
            m.estop_clear()
            time.sleep(1.5)
        if m.estop.latched:
            raise RuntimeError("the e-stop latch does not clear")
        m.publish_now()
        time.sleep(0.6)
        if self.screen() != "LockedScreen":
            self.ui("TAP 180 150")
        self.until("Locked", lambda: self.screen() == "LockedScreen")
        time.sleep(3.2)  # the longest banner (kDriveRefusedShowMs) has gone

    def drive(self) -> tuple[float, float]:
        """Push forward on Locked until the HMI asks; then wait for Drive. (pushed, asked)"""
        t0 = time.monotonic()
        self.hold_stick(0, 1, 0)
        ask = lambda: self.since(t0, spec.ROS_TOPIC_DRIVE_COMMAND)  # noqa: E731
        self.until("drive request", ask)
        self.until("Drive", lambda: self.screen() == "DriveScreen")
        return t0, ask()[0][0]


def ms(a: float, b: float) -> float:
    return round((b - a) * 1000, 1)


# --- scenarios: each returns {"exact": ..., "timing": ..., "periods": ...} -----------------
def s_endpoints(r: Rig) -> dict:
    ends = lambda d: sorted({(e.topic_name, e.type_name, e.reliability)  # noqa: E731
                             for e in d.values()})
    return {"exact": {"writers": ends(r.mib.discovered_writers),
                      "readers": ends(r.mib.discovered_readers)}}


def s_streams(r: Rig) -> dict:
    t0 = time.monotonic()
    time.sleep(10)
    exact, periods = {}, {}
    for topic, name in STREAMS.items():
        e = r.since(t0, topic)
        gaps = [(b[0] - a[0]) * 1000 for a, b in zip(e, e[1:])]
        periods[name] = round(statistics.mean(gaps), 2) if gaps else 0
        exact[name] = sorted({json.dumps(x[2]) for x in e})
    return {"exact": exact, "periods": periods}


def s_stick_map(r: Rig) -> dict:
    r.mib.system_state = spec.MIB_SYSTEM_STATE_SHARED
    r.mib.publish_now()
    r.until("Drive", lambda: r.screen() == "DriveScreen")
    time.sleep(1.0)
    grid = [(0, 0, 0)] + [(x if i == 0 else 0, x if i == 1 else 0, x if i == 2 else 0)
                          for i in range(3) for x in (-1, -0.5, -0.12, 0.12, 0.5, 1)]
    grid += [(0.7, 0.7, 0), (-0.7, 0.7, 0), (0.7, -0.7, 0.5), (-0.7, -0.7, -0.5), (1, 1, 1)]
    values = {}
    for p in grid:
        r.hold_stick(*p)
        time.sleep(1.0)  # twist's 80 ms lowpass has settled to 4 decimals
        values[str(p)] = r.sticks(time.monotonic() - 0.2)[-1]
    return {"exact": values}


def s_locked_gate(r: Rig) -> dict:
    """Any push but forward on Locked moves nothing and asks for nothing."""
    t0 = time.monotonic()
    for p in ((1, 0, 0), (-1, 0, 0), (0, -1, 0), (0, 0, 1)):
        r.hold_stick(*p)
        time.sleep(0.8)
    r.let_go()
    return {"exact": {"sticks": sorted({json.dumps(v) for v in r.sticks(t0)}),
                      "requests": r.requests(t0), "screen": r.screen()}}


def s_drive_cycle(r: Rig) -> dict:
    t0, asked = r.drive()
    time.sleep(1.0)
    held = any(any(v[:3]) for v in r.sticks(t0))  # still held forward: must stay centred
    r.let_go()
    time.sleep(0.5)
    r.hold_stick(0, 1, 0)
    live = r.until("the stick drives", r.moving)
    time.sleep(0.5)
    value = r.sticks(time.monotonic() - 0.2)[-1]
    r.let_go()  # before the picture: it blocks the stick's connection for seconds
    time.sleep(0.3)
    shot = r.shot("drive")
    t1 = time.monotonic()
    r.ui("BTN 1")
    stop = lambda: r.since(t1, spec.ROS_TOPIC_DRIVE_COMMAND)  # noqa: E731
    r.until("stop request", stop)
    locked = r.until("Locked", lambda: r.screen() == "LockedScreen")
    r.ui("BTN 0")
    return {"exact": {"requests": r.requests(t0), "moved_while_held": held, "value": value,
                      "shots": [shot]},
            "timing": {"push_to_request": ms(t0, asked), "button_to_stop": ms(t1, stop()[0][0]),
                       "button_to_locked": ms(t1, locked)}, "live": live > 0}


def stopped_by(r: Rig, name: str, act) -> dict:
    """Driving at full stick, then `act`: how long until the stick is centred, and what shows."""
    t0, _ = r.drive()
    r.let_go()
    time.sleep(0.5)
    r.hold_stick(0, 1, 0)
    r.until("the stick drives", r.moving)
    t1 = time.monotonic()
    act()
    r.until("stick centred", lambda: not r.moving(), 8)
    last = [e[0] for e in r.since(t1, spec.ROS_TOPIC_JOYSTICK_XY_TWIST) if any(e[2][:3])]
    r.until("Locked", lambda: r.screen() == "LockedScreen", 8)
    r.let_go()
    time.sleep(0.8)
    shot = r.shot(name)
    return {"exact": {"requests": r.requests(t0), "shots": [shot]},
            "timing": {"to_centred": ms(t1, last[-1]) if last else 0.0}}


def s_stop_error(r: Rig) -> dict:
    def act():
        r.mib.system_state, r.mib.error_message = spec.MIB_SYSTEM_STATE_ERROR, "Bench fault"
        r.mib.publish_now()
    return stopped_by(r, "stop-error", act)


def s_stop_link_loss(r: Rig) -> dict:
    def act():  # timed from the MIB's last message, not from somewhere in its 500 ms period
        r.mib.publish_now()
        r.mib.paused = True
    return stopped_by(r, "stop-link", act)


def s_stop_estop(r: Rig) -> dict:
    return stopped_by(r, "stop-estop", r.mib.estop_engage)


def s_refused(r: Rig) -> dict:
    r.mib.refuse_drive = True
    t0 = time.monotonic()
    r.hold_stick(0, 1, 0)
    r.until("drive request", lambda: r.requests(t0))
    time.sleep(1.0)
    r.let_go()
    time.sleep(0.2)
    shot = r.shot("refused")
    time.sleep(2.5)
    return {"exact": {"requests": r.requests(t0), "screen": r.screen(), "shots": [shot]}}


def s_exit_refused(r: Rig) -> dict:
    t0, _ = r.drive()
    r.let_go()
    r.mib.refuse_stop = True
    time.sleep(0.5)
    r.ui("BTN 1")
    time.sleep(1.8)
    r.ui("BTN 0")
    time.sleep(0.8)
    shot = r.shot("exit-refused")
    out = {"exact": {"requests": r.requests(t0), "screen": r.screen(), "shots": [shot]}}
    r.mib.refuse_stop = False
    return out


def s_states(r: Rig) -> dict:
    """What each MIB state shows, and whether the stick goes out in it."""
    out, shots = {}, []
    for state in range(9):  # 8 is a state this firmware does not know
        r.rest()
        r.mib.system_state = state
        r.mib.publish_now()
        time.sleep(2.0)
        shots.append(r.shot(f"state-{state}"))
        t0 = time.monotonic()
        r.hold_stick(0.6, 0, 0)
        time.sleep(0.7)
        out[state] = {"screen": r.screen(), "stick_live": any(any(v[:3]) for v in r.sticks(t0)),
                      "requests": r.requests(t0)}
        r.let_go()
        time.sleep(0.3)
    return {"exact": {"states": out, "shots": shots}}


def s_seat(r: Rig) -> dict:
    """Every focus stop of the seat pages, pressed once each."""
    t0 = time.monotonic()
    with r.lock:
        r.hmi.go("Seat")
    time.sleep(0.5)
    shots, stops = [r.shot("seat")], []
    for i in range(6):
        r.ui("KEY ENTER")
        time.sleep(0.5)
        stops.append(r.screen())
        shots.append(r.shot(f"seat-{i}"))
        r.ui("KEY RIGHT")
        time.sleep(0.12)
        r.ui("KEY NONE")
        time.sleep(0.4)
    return {"exact": {"requests": r.requests(t0), "stops": stops, "shots": shots}}


def s_walk(r: Rig) -> dict:
    """Every menu row in both themes. Live pages, and the two whose long labels scroll, are
    visited, not compared: tests/host/app compares those frame by frame."""
    live = ("Joystick", "Log", "Internet Settings", "Diagnostics", "UI Settings")
    names, shots = [], []
    # The first THEME after a boot repaints every label in the export's colours, and the
    # firmware corrects them only when the theme changes: make it change.
    r.ui("THEME 1")
    time.sleep(0.5)
    for theme in (0, 1):
        r.ui(f"THEME {theme}")
        for row in hmi_ui.MENU_ROWS[1:]:
            with r.lock:
                r.hmi.go(row)
            time.sleep(1.0)
            names.append([theme, row, r.screen()])
            shot = r.shot(f"walk-{theme}-{row.replace(' ', '-').lower()}")
            if row not in live:
                shots.append(shot)
            r.ui("TAP 180 150")
            time.sleep(0.5)
    r.ui("THEME 0")
    return {"exact": {"screens": names, "shots": shots}}


SCENARIOS = {n[2:]: f for n, f in list(globals().items()) if n.startswith("s_")}


def run(a) -> int:
    r = Rig(a)
    r.until("the HMI's stick stream", lambda: r.since(0, spec.ROS_TOPIC_JOYSTICK_XY_TWIST), 25)
    others = [w for w in r.mib.discovered_writers.values()
              if w.topic_name == spec.ROS_TOPIC_MIB_STATUS]
    if others:
        print("REFUSED: another MIB is on the network; nothing was commanded")
        return 2
    bad = 0
    for name in a.only.split(",") if a.only else SCENARIOS:
        t0 = time.monotonic()
        r.stick.worst_gap = 0.0
        try:
            r.rest()
            result = SCENARIOS[name](r)
        except (TimeoutError, RuntimeError, OSError, IndexError) as e:
            result = {"error": f"{type(e).__name__}: {e}"}
            bad += 1
        # 300 ms without a STICK line gives the real stick back (kStickInjectMs)
        if r.stick.worst_gap > 0.28:
            result["lapse_ms"] = round(r.stick.worst_gap * 1000)
        (r.out / f"{name}.json").write_text(json.dumps(result, indent=1, sort_keys=True) + "\n")
        print(f"{name:14} {result.get('error') or 'recorded'}"
              f"{' LAPSE' if 'lapse_ms' in result else ''}  {time.monotonic() - t0:.0f} s",
              flush=True)
    r.rest()
    r.ui("STICK OFF")
    return 1 if bad else 0


def differences(ref: dict, new: dict, same_shot) -> list[str]:
    """Why two results of one scenario are not the same; [] when they are."""
    for side, d in (("reference", ref), ("new", new)):
        if "error" in d:
            return [f"{side} did not finish: {d['error']}"]
        if "lapse_ms" in d:
            return [f"{side} lost the injected stick for {d['lapse_ms']} ms: run it again"]
    out = []
    a, b = json.loads(json.dumps(ref.get("exact", {}))), json.loads(json.dumps(new.get("exact", {})))
    for key in sorted(set(a) | set(b)):
        if a.get(key) != b.get(key):
            out.append(f"{key}: {json.dumps(a.get(key))} -> {json.dumps(b.get(key))}")
    out += [f"screenshot {s} differs" for s in a.get("shots", []) if not same_shot(s)]
    for key in sorted(set(ref.get("timing", {})) | set(new.get("timing", {}))):
        x, y = ref["timing"].get(key, math.inf), new["timing"].get(key, math.inf)
        if not abs(x - y) <= TIMING_TOLERANCE_MS:
            out.append(f"{key}: {x} ms -> {y} ms")
    for key in sorted(set(ref.get("periods", {})) | set(new.get("periods", {}))):
        x, y = ref["periods"].get(key, 0), new["periods"].get(key, 0)
        if not abs(x - y) <= PERIOD_TOLERANCE * x:
            out.append(f"{key} period: {x} ms -> {y} ms")
    return out


def compare(a) -> int:
    from PIL import Image, ImageChops
    ref, new, failed = pathlib.Path(a.ref), pathlib.Path(a.new), 0

    def same_shot(name: str) -> bool:
        x, y = (Image.open(d / f"{name}.png").convert("RGB") for d in (ref, new))
        if x.size != y.size:
            return False
        box = (0, TOP_BAR_PX, *x.size)
        return ImageChops.difference(x.crop(box), y.crop(box)).getbbox() is None

    names = sorted({p.stem for d in (ref, new) for p in d.glob("*.json")})
    for name in names:
        files = [d / f"{name}.json" for d in (ref, new)]
        if not all(f.exists() for f in files):
            why = ["only in one of the runs"]
        else:
            why = differences(*(json.loads(f.read_text()) for f in files), same_shot)
        failed += bool(why)
        print(f"{'DIFFERS' if why else 'same':8} {name}", *(f"\n           {w}" for w in why))
    print(f"{len(names) - failed} of {len(names)} scenarios the same")
    return 1 if failed or not names else 0


def selftest(_a) -> int:
    base = {"exact": {"requests": [[1, 2]], "shots": ["x"]}, "timing": {"t": 100.0},
            "periods": {"p": 33.0}}
    yes, no = (lambda _s: True), (lambda _s: False)
    changed = lambda **k: {**base, **k}  # noqa: E731
    cases = [("equal", base, base, yes, False),
             ("message", base, changed(exact={"requests": [], "shots": ["x"]}), yes, True),
             ("missing key", base, changed(exact={}), yes, True),
             ("pixel", base, base, no, True),
             ("timing inside", base, changed(timing={"t": 240.0}), yes, False),
             ("timing outside", base, changed(timing={"t": 260.0}), yes, True),
             ("timing missing", base, changed(timing={}), yes, True),
             ("period", base, changed(periods={"p": 40.0}), yes, True),
             ("period missing", base, changed(periods={}), yes, True),
             ("error", base, {"error": "x"}, yes, True),
             ("lapse", changed(lapse_ms=400), base, yes, True)]
    bad = [n for n, x, y, shot, want in cases if bool(differences(x, y, shot)) != want]
    print(f"parity selftest: {len(cases) - len(bad)}/{len(cases)} pass", *bad)
    return 1 if bad else 0


def main() -> int:
    p = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    s = p.add_subparsers(required=True)
    q = s.add_parser("run")
    q.set_defaults(fn=run)
    q.add_argument("--host", required=True)
    q.add_argument("--bind", required=True, help="this PC's address on the board's network")
    q.add_argument("--out", required=True)
    q.add_argument("--only", help="scenarios, comma separated")
    q.add_argument("--cal", required=True,
                   help='the board\'s calibration, mV: {"h":[min,mid,max],"v":[...],"t":[...]}')
    q = s.add_parser("compare")
    q.set_defaults(fn=compare)
    q.add_argument("ref")
    q.add_argument("new")
    s.add_parser("selftest").set_defaults(fn=selftest)
    a = p.parse_args()
    return a.fn(a)


if __name__ == "__main__":
    sys.exit(main())
