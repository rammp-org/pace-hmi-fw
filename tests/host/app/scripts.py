"""Scripts for the whole-app host test: what happens to the HMI, and when.

`walk()` visits every screen and every kind of event once. `monkey(seed)` is a random session
that knows where the menu is, so it reaches the screens instead of tapping at nothing.
"""

from __future__ import annotations

import random

CENTRE = (1493, 1505, 1494)
LOW, HIGH = (12, 8, 17), (2964, 2954, 2958)
MENU_KEY = (360, 1200)
ROWS = ["drive", "seat", "bench", "diagnostics", "internet", "joystick", "log", "skunk",
        "settings"]
KEYPAD = [(x, y) for y in (560, 700, 840, 980) for x in (130, 360, 590)]  # 1..9, then the last row
PIN = "1234"
CALIBRATE = (512, 980)
SEAT_CONTROL, SWIVEL = (190, 792), (500, 792)
HAPTIC, SELF_TEST, SEAT_UP, PUSH_ASSIST, FPS, RESTART = [
    (x, y) for y in (450, 710, 960) for x in (170, 540)]
WIFI_CHOICE, WIFI_NETWORK, NET_RESTART = (476, 456), (360, 662), (360, 1024)
NETWORK_ROW_1 = 490
KEYBOARD = {"a": (100, 900), "ok": (680, 1090)}


class Script:
    def __init__(self, start_ms: int = 2500) -> None:
        self.now = start_ms
        self.lines: list[str] = []

    def do(self, command: str, then_ms: int = 0) -> "Script":
        self.lines.append(f"{self.now} {command}")
        self.now += then_ms
        return self

    def tap(self, x: int, y: int, held_ms: int = 80, then_ms: int = 250) -> "Script":
        return self.do(f"touch {x} {y}", held_ms).do("release", then_ms)

    def swipe(self, x0: int, y0: int, x1: int, y1: int, ms: int = 200) -> "Script":
        for i in range(5):
            self.do(f"touch {x0 + (x1 - x0) * i // 4} {y0 + (y1 - y0) * i // 4}", ms // 5)
        return self.do("release", 300)

    def stick(self, x: float, y: float, twist: float = 0.0, held_ms: int = 0) -> "Script":
        """-1..1 per axis, y = +1 forward; let go after held_ms, or keep it with 0."""
        raw = [CENTRE[i] + v * ((HIGH[i] - CENTRE[i]) if v > 0 else (CENTRE[i] - LOW[i]))
               for i, v in enumerate((x, -y, twist))]
        self.do("stick {:.0f} {:.0f} {:.0f}".format(*raw), held_ms)
        if held_ms:
            self.do("stick {} {} {}".format(*CENTRE), 200)
        return self

    def button(self, held_ms: int = 80, then_ms: int = 250) -> "Script":
        return self.do("button 1", held_ms).do("button 0", then_ms)

    def menu(self, row: str) -> "Script":
        self.tap(*MENU_KEY, then_ms=500)
        return self.tap(300, 195 + 102 * ROWS.index(row) + 50, then_ms=900)

    def pin(self, digits: str = PIN) -> "Script":
        for d in digits:
            x, y = KEYPAD[(int(d) - 1) if d != "0" else 10]
            self.tap(x, y, then_ms=150)
        return self

    def calibrate(self, stop_after: int = 8, by_button: bool = False,
                  reach: float = 1.0) -> "Script":
        """A calibration run on the joystick screen: all 8 steps, or the first few and cancel."""
        self.menu("joystick")
        hold = (lambda: self.button(2500, 300)) if by_button else (
            lambda: self.tap(*CALIBRATE, held_ms=2500, then_ms=300))
        hold()
        self.now += 3000
        for step, (x, y, twist) in enumerate(
                [(-1, 0, 0), (1, 0, 0), (0, 1, 0), (0, -1, 0), (0, 0, 1), (0, 0, -1)], 2):
            if step > stop_after:
                hold()
                self.now += 4000
                return self
            self.stick(x * reach, y * reach, twist * reach, held_ms=1800)
        self.now += 5500
        return self

    def wifi(self, row: int, password: str = "") -> "Script":
        """Internet Settings: WiFi, pick the network in this row, type its password."""
        self.menu("internet").tap(*WIFI_CHOICE).tap(*WIFI_NETWORK, then_ms=3200)
        self.shot(f"networks_{row}")
        self.tap(360, NETWORK_ROW_1 + 116 * row, then_ms=600).shot(f"password_{row}")
        for c in password:
            self.tap(*KEYBOARD[c], then_ms=120)
        if password:
            self.tap(*KEYBOARD["ok"])
        self.now += 3800
        return self

    def shot(self, name: str) -> "Script":
        return self.do(f"shot {name}")

    def end(self, after_ms: int = 1500) -> str:
        self.now += after_ms
        self.do("end")
        return "\n".join(self.lines) + "\n"


def walk() -> str:
    s = Script()
    s.shot("locked").stick(0, 1, held_ms=1600).shot("refused_no_mib")
    s.do("mib on", 1200)
    for row in ROWS[1:]:
        s.menu(row).shot(row)
        s.stick(0, -1, held_ms=300).stick(1, 0, held_ms=300).shot(row + "_moved")
    s.menu("drive")
    s.stick(0, 1, held_ms=1600).do("mib speed 1.7", 2500).shot("driving")
    s.stick(0.4, 0.8, -0.3, held_ms=1500).tap(120, 900).tap(600, 900).shot("profile")
    s.button(1500, 1500).shot("stopped")
    s.stick(0, 1, held_ms=1600)
    s.now += 2000
    s.do("gpio 2 0", 800).shot("estop").do("gpio 2 1", 500)
    s.do("latch start", 800).shot("latched").do("latch clear", 3000).shot("cleared")
    s.do("mib state 3").do("mib texts FAULT|MOTOR FAULT|Power-cycle", 1200).shot("fault")
    s.do("mib state 1").do("mib texts |No error|", 1200)
    s.do("mib off", 3500).shot("link_lost").do("link 1", 800).shot("cable")
    s.do("link -1").do("mib on", 1200).shot("back")
    return s.end()


def tour() -> str:
    """What the walk leaves out: the long procedures, and the answers no."""
    s = Script()
    s.do("mib on", 1200)
    s.calibrate().shot("calibrated")
    s.calibrate(stop_after=4, by_button=True).shot("calibration_cancelled")
    s.menu("joystick").tap(*CALIBRATE, held_ms=2500).stick(0.3, 0)
    s.now += 40000
    s.shot("calibration_timed_out").do("stick {} {} {}".format(*CENTRE), 500)
    s.calibrate(stop_after=5)
    s.menu("seat").tap(190, 420).shot("seat_axis").tap(170, 700).tap(520, 700).shot("seat_stepped")
    for name, where in (("seat", SEAT_CONTROL), ("swivel", SWIVEL)):
        s.menu("seat").tap(*where, then_ms=600).shot(name + "_control")
        for x, y in ((0, 1), (0, -0.5), (1, 0), (-0.4, 0)):
            s.stick(x, y, held_ms=700)
        s.tap(88, 300, then_ms=500).shot(name + "_back")
    s.menu("skunk").tap(*HAPTIC, then_ms=1500).tap(*SEAT_UP, then_ms=800)
    s.tap(*FPS, then_ms=1500).shot("fps").tap(*FPS)
    s.tap(*SELF_TEST, then_ms=1500).shot("selftest").now += 60000
    s.shot("selftest_done").button().shot("selftest_left")
    s.menu("skunk").tap(*PUSH_ASSIST, then_ms=1500).shot("push_assist")
    s.do("mib state 7", 1200).shot("push_assist_on").do("mib ignore")
    s.stick(0, 1, held_ms=2600)
    s.tap(*MENU_KEY, then_ms=2500).shot("push_assist_kept")
    s.do("mib obey").tap(*MENU_KEY, then_ms=2500).shot("push_assist_left")
    s.do("mib state 1", 800).do("mib ignore").menu("drive").stick(0, 1, held_ms=1600)
    s.now += 700
    s.shot("drive_not_granted").now += 6000
    s.do("mib state 2", 1500).tap(*MENU_KEY, then_ms=1200)
    s.shot("exit_refused").now += 3000
    s.do("mib obey").do("mib state 4", 1500).shot("autonomous")
    s.stick(0.6, 0, held_ms=500).do("mib state 5", 1500).shot("shared").do("mib state 1", 1500)
    for link in range(5):
        s.do(f"link {link}", 1200).menu("internet").shot(f"link_{link}")
        s.menu("drive").stick(0, 1, held_ms=1600)
    s.do("link -1", 1500)
    s.wifi(1, "aaa").wifi(1, "aaaaaaaa").shot("joined")
    s.wifi(3, "aaaaaaaa").shot("not_found").wifi(2).shot("cafe")
    s.do("wifi 0").wifi(0, "aaaaaaaa").shot("no_wifi").do("wifi 1")
    s.menu("internet").tap(*NET_RESTART, then_ms=1500)
    return s.end()


FLOATS = ["0", "1.5", "-3.25", "12.5", "250", "nan", "inf", "-40", "0.04"]
TEXTS = ["|No error|", "OK|No error|", "FAULT|MOTOR FAULT|Power-cycle",
         "A STATUS MUCH TOO LONG|" + "E" * 90 + "|" + "F" * 60, "||", "LOW BATT|Battery low|Charge now"]


def monkey(seed: int, seconds: int = 90) -> str:
    r = random.Random(seed)
    s = Script(r.choice([200, 1500, 2500]))
    end = s.now + seconds * 1000

    def body_tap() -> None:
        s.tap(r.randrange(20, 700), r.randrange(180, 1110), r.choice([40, 80, 200, 600, 1300]),
              r.choice([60, 200, 500]))

    def push() -> None:
        x, y = r.choice([(0, 1), (0, -1), (1, 0), (-1, 0), (r.uniform(-1, 1), r.uniform(-1, 1))])
        s.stick(x, y, r.choice([0, 0, 0, r.uniform(-1, 1)]), r.choice([60, 120, 300, 1200, 2500]))

    def estop() -> None:
        pin = r.choice([2, 2, 2, 47])
        s.do(f"gpio {pin} 0", r.choice([5, 400, 1500])).do(f"gpio {pin} 1", r.choice([50, 800]))

    def mib() -> None:
        s.do(r.choice([
            f"mib state {r.choice([0, 1, 1, 2, 2, 3, 4, 5, 6, 7, 9])}",
            f"mib profile {r.randrange(4)}", f"mib speed {r.choice(FLOATS)}",
            "mib seat " + " ".join(r.choice(FLOATS) for _ in range(4)),
            "mib texts " + r.choice(TEXTS),
            f"mib time {r.choice([0, 1767268800, 1790000000, 5])} {r.choice([0, -420, 330])}",
            "mib ignore", "mib obey", "mib obey", f"mib slow {r.choice([1, 40, 900])}",
            "battery {} {} {}".format(r.randrange(2), r.choice(["0.05", "0.63", "nan", "1"]),
                                      r.choice(["25.1", "nan"])),
            f"diag {r.randrange(4) and 1} " + " ".join(
                str(r.choice([0, 7, -45, 99999, r.randrange(-500, 5000)])) for _ in range(12)),
            f"motors {r.choice([0, 1, 3, 8, 16, 20])} {r.randrange(6)}",
        ]), r.choice([0, 100, 700]))

    def link() -> None:
        if r.random() < 0.5:
            s.do("mib off", r.choice([300, 2600])).do("mib on", 300)
        else:
            s.do(f"link {r.randrange(5)}", r.choice([200, 1500])).do("link -1", 200)

    def latch() -> None:
        s.do("latch start").do(r.choice(["latch clear", "latch clear", "latch engage"]),
                               r.choice([200, 2500]))

    def bench() -> None:
        s.menu("bench").pin(r.choice([PIN, PIN, PIN, "1111", "12"]))
        s.now += 600

    def drive() -> None:
        s.do("mib on").do("mib obey").do("mib state 1", 700).menu("drive")
        s.stick(0, 1, held_ms=1500)
        s.now += 1800
        s.stick(r.uniform(-1, 1), r.uniform(-1, 1), r.uniform(-1, 1), r.choice([400, 2000]))
        if r.random() < 0.5:
            s.button(1500, 800)

    def other() -> None:
        s.do(*r.choice([("light 1", 60), ("brightness 40", 50), ("adc 0", 300), ("adc 1", 50),
                        ("wifi 0", 50), ("wifi 1", 50), ("selftest", 400), ("mib on", 200),
                        ("adc 1", 50), ("mib on", 100)]))

    def calibration() -> None:
        s.calibrate(r.choice([2, 4, 7, 8, 8, 8]), r.random() < 0.3, r.choice([1, 1, 0.8, 0.2]))

    def seat() -> None:
        s.do("mib state 1", 300).menu("seat").tap(*r.choice([SEAT_CONTROL, SWIVEL]), then_ms=500)
        for _ in range(r.randrange(1, 4)):
            push()

    def push_assist() -> None:
        s.menu("skunk").tap(*PUSH_ASSIST, then_ms=300).do("mib state 7", 600)
        r.choice([push, s.button, lambda: s.tap(*MENU_KEY), estop])()
        s.do("mib state 1", 300)

    actions = [(calibration, 1), (seat, 3), (push_assist, 1),
               (lambda: s.wifi(r.randrange(5), r.choice(["", "aaa", "aaaaaaaa"])), 1),
               (lambda: s.menu("skunk").tap(*SELF_TEST), 0.5),
               (body_tap, 26), (push, 24), (lambda: s.button(r.choice([60, 250, 700, 1500])), 14),
               (lambda: s.menu(r.choice(ROWS)), 14), (mib, 10), (estop, 3), (link, 3),
               (latch, 2), (bench, 3), (drive, 5), (other, 4),
               (lambda: s.swipe(360, 900, 360, r.choice([300, 1100])), 2),
               (lambda: s.tap(*MENU_KEY), 3)]
    if r.random() < 0.9:
        s.do("mib on", 300)
    while s.now < end:
        r.choices([a for a, _ in actions], [w for _, w in actions])[0]()
        if r.random() < 0.15:
            s.now += r.choice([500, 2000, 4000])
    s.do("adc 1").shot("last")
    return s.end()


# A stick calibrated on the bench board. Without it this stick's rest reads as "left held",
# which closes the menu as soon as it opens.
CALIBRATION = ("# joystick calibration, raw ADC mV: min center max\nversion 1\n"
               "horizontal 12.0 1493.0 2964.0\nvertical 8.0 1505.0 2954.0\ntwist 17.0 1494.0 2958.0\n")


def files(seed: int) -> dict[str, str]:
    """What is in the storage partition at boot."""
    r = random.Random(~seed)
    out = {}
    if r.random() < 0.9:
        out["joystick_cal.txt"] = CALIBRATION
    if r.random() < 0.7:
        names = [("brightness", 5, 100), ("theme", 0, 1), ("menu_slide", 0, 1), ("flip", 0, 1),
                 ("stick_sensitivity", 1, 10), ("stick_invert_x", 0, 1), ("stick_invert_y", 0, 1),
                 ("stick_swap", 0, 1), ("sounds", 0, 1), ("estop_pin", 0, 1),
                 ("estop_type", 0, 1), ("drive_start", 0, 1), ("network", 0, 1)]
        chance = r.choice([0.15, 0.5])
        out["settings.txt"] = "".join(f"{n} {r.randint(lo, hi)}\n" for n, lo, hi in names
                                      if r.random() < chance)
    return out
