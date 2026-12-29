#!/usr/bin/env python3
"""Does this tree behave like the release? Runs both on the PC and compares all they do.

    compare.py                          # the walk, the tour and 60 random sessions
    compare.py --seeds 1000-1999        # more random sessions
    compare.py --only walk --shots DIR  # and save the pictures of both

Same = the same trace: every frame, log line, message, sound, buzz and file, at the same
simulated microsecond. See README.md.
"""

from __future__ import annotations

import argparse
import concurrent.futures
import os
import pathlib
import subprocess
import sys
import tempfile

import scripts

HERE = pathlib.Path(__file__).resolve().parent
ROOT = HERE.parents[2]

# What this tree must behave like. Moves only in a pull request that changes behaviour on purpose.
REFERENCE = "v6.1.0-alpha"


def sh(*command, **kwargs) -> str:
    return subprocess.run(command, check=True, text=True, stdout=subprocess.PIPE, **kwargs).stdout


def tree_of(ref: str, cache: pathlib.Path) -> pathlib.Path:
    """The commit's files, with its submodule, in a folder of their own."""
    commit = sh("git", "rev-parse", f"{ref}^{{commit}}", cwd=ROOT).strip()
    tree = cache / f"tree-{commit[:12]}"
    if not (tree / ".ready").exists():
        tree.mkdir(parents=True, exist_ok=True)
        archive = subprocess.Popen(["git", "archive", commit, "main", "components"], cwd=ROOT,
                                   stdout=subprocess.PIPE)
        subprocess.run(["tar", "-x", "-C", str(tree)], stdin=archive.stdout, check=True)
        if archive.wait() != 0:
            sys.exit("git archive failed")
        spec = sh("git", "rev-parse", f"{commit}:external/rammp-rtps", cwd=ROOT).strip()
        sub = tree / "external" / "rammp-rtps"
        sub.mkdir(parents=True, exist_ok=True)
        archive = subprocess.Popen(["git", "archive", spec], cwd=ROOT / "external" / "rammp-rtps",
                                   stdout=subprocess.PIPE)
        subprocess.run(["tar", "-x", "-C", str(sub)], stdin=archive.stdout, check=True)
        if archive.wait() != 0:
            sys.exit("the submodule does not have the commit this tree pins")
        (tree / ".ready").touch()
    return tree


def build(tree: pathlib.Path, out: pathlib.Path, *options: str) -> pathlib.Path:
    out.mkdir(parents=True, exist_ok=True)
    log = out / "build.log"
    with log.open("w") as f:
        ok = subprocess.run(["cmake", "-G", "Ninja", "-S", str(HERE), "-B", str(out),
                             f"-DFW_ROOT={tree}", *options], stdout=f, stderr=f).returncode == 0
        ok = ok and subprocess.run(["ninja", "-C", str(out)], stdout=f, stderr=f).returncode == 0
    if not ok:
        errors = [x for x in log.read_text(errors="replace").splitlines() if "error" in x.lower()]
        sys.exit(f"build of {tree} failed, see {log}\n" + "\n".join(errors[:12]))
    return out / "app"


def play(app: pathlib.Path, script: pathlib.Path, trace: pathlib.Path, files: dict[str, str],
         jitter: int = 0, shots: pathlib.Path | None = None) -> str:
    """Runs one script. Returns "" or what went wrong."""
    with tempfile.TemporaryDirectory() as home:
        # A relative storage path: it is in the log, and so on the Log screen
        storage = pathlib.Path(home, "storage")
        storage.mkdir()
        for name, text in files.items():
            (storage / name).write_text(text)
        command = [str(app), "--script", str(script), "--trace", str(trace)]
        if jitter:
            command += ["--jitter", str(jitter)]
        if shots:
            shots.mkdir(parents=True, exist_ok=True)
            command += ["--shots", str(shots)]
        env = {**os.environ, "APP_STORAGE": "storage", "TZ": "UTC"}
        try:
            done = subprocess.run(command, cwd=home, env=env, timeout=300, stderr=subprocess.PIPE,
                                  stdout=subprocess.DEVNULL, text=True, errors="replace")
        except subprocess.TimeoutExpired:
            return "timed out"
    return "" if done.returncode == 0 else f"exit {done.returncode}: {done.stderr[-600:]}"


def first_difference(a: list[str], b: list[str]) -> int | None:
    for i, (x, y) in enumerate(zip(a, b)):
        if x != y:
            return i
    return None if len(a) == len(b) else min(len(a), len(b))


def session(name: str, text: str, files: dict[str, str], jitter: int, ref: pathlib.Path,
            new: pathlib.Path, out: pathlib.Path, shots: pathlib.Path | None) -> tuple[bool, str]:
    script = out / f"{name}.script"
    script.write_text(text)
    traces = []
    failures = []
    for label, app in (("ref", ref), ("new", new)):
        trace = out / f"{name}.{label}.trace"
        failures.append(play(app, script, trace, files, jitter,
                             shots / f"{name}-{label}" if shots else None))
        traces.append(trace.read_text(errors="replace").splitlines() if trace.exists() else [])
    at = first_difference(*traces)
    if at is None and failures[0] == failures[1]:
        frames = sum(" FRAME " in x for x in traces[0])
        for path in (script, out / f"{name}.ref.trace", out / f"{name}.new.trace"):
            if not failures[0]:
                path.unlink()
        note = f"  BOTH FAILED: {failures[0]}" if failures[0] else ""
        return not failures[0], f"{name}: same, {len(traces[0])} events, {frames} frames{note}"
    lines = [f"{name}: DIFFERENT"]
    lines += [f"  {label}: {f}" for label, f in zip(("ref", "new"), failures) if f]
    if at is not None:
        lines += [f"      {x[:170]}" for x in traces[0][max(0, at - 6):at]]
        lines += [f"  ref {x[:170]}" for x in traces[0][at:at + 4]]
        lines += [f"  new {x[:170]}" for x in traces[1][at:at + 4]]
    return False, "\n".join(lines)


def seeds_of(text: str) -> list[int]:
    first, _, last = text.partition("-")
    return list(range(int(first), int(last or first) + 1))


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawTextHelpFormatter)
    ap.add_argument("--ref", default=REFERENCE, help="a commit or tag to compare this tree with")
    ap.add_argument("--seeds", default="1-60")
    ap.add_argument("--seconds", type=int, default=90, help="simulated length of a session")
    ap.add_argument("--only", choices=["walk", "random"])
    ap.add_argument("--shots", type=pathlib.Path)
    ap.add_argument("--jobs", type=int, default=max(1, (os.cpu_count() or 2) - 2))
    ap.add_argument("--out", type=pathlib.Path,
                    default=pathlib.Path.home() / "hmi-build" / "app-compare")
    args = ap.parse_args()
    args.out = args.out.resolve()
    args.shots = args.shots and args.shots.resolve()
    args.out.mkdir(parents=True, exist_ok=True)
    ref = build(tree_of(args.ref, args.out), args.out / "ref")
    new = build(ROOT, args.out / "new")
    jobs = []
    if args.only != "random":
        calibrated = {"joystick_cal.txt": scripts.CALIBRATION}
        jobs += [("walk", scripts.walk(), calibrated, 0), ("tour", scripts.tour(), calibrated, 0)]
    if args.only != "walk":
        jobs += [(f"random-{n}", scripts.monkey(n, args.seconds), scripts.files(n),
                  n if n % 3 == 0 else 0) for n in seeds_of(args.seeds)]
    bad = 0
    with concurrent.futures.ThreadPoolExecutor(args.jobs) as pool:
        futures = [pool.submit(session, *job, ref, new, args.out, args.shots) for job in jobs]
        for future in futures:
            ok, text = future.result()
            bad += not ok
            if not ok or len(jobs) <= 70:
                print(text, flush=True)
    print(f"app compare: {len(jobs) - bad} of {len(jobs)} the same -> {'FAIL' if bad else 'PASS'}")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
