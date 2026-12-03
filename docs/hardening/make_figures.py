"""Figure and numbers for the HMI hardening PR. Run from the repo root:

    python3 docs/hardening/make_figures.py <path to alex_style dir>

draws hmi-ping-stress-before.png from hmi-ping-stress-before.csv, which is committed next to
this script. To rebuild that CSV from the stress run's own logs (they are not in the repo):

    python3 docs/hardening/make_figures.py <path to alex_style dir> \
        --from-logs stress-run-before.json soak/ping.csv soak/spdp.csv

What the CSV holds: the run on 2026-12-02 against the HMI image that is on the chair
(#30's 502980c plus the working-tree changes of commit 8f5e1c9, espp 1.4.3). The chair's Jetson
pinged the HMI once a second all night and listened to its SPDP announcements. Each row is one
test's window, taken from the runner's JSON (start time, number of pings). The three T4 runs that
a harness bug cut to 10 to 17 s are left out; their reruns are in.

espp-same-guid-restart.csv is not drawn. It is the host test behind the espp bump: a peer sends
200 samples on a reliable and a best-effort topic, restarts inside its lease with the same GUID
and sequence numbers from 1, and sends 50 more. The test is built against each espp tag with
static pools (clang, UBSan). espp's own pc/tests/rtps_participant_restart covers the same case.
"""
import csv
import json
import math
import statistics
import sys
from pathlib import Path

OUT = Path(__file__).parent
CSV = OUT / "hmi-ping-stress-before.csv"
FIELDS = ["test", "what", "start_local", "pings", "lost", "loss_pct", "rtt_median_ms",
          "rtt_p95_ms", "rtt_max_ms", "longest_announce_gap_s"]

# Runner's test name -> (label, what the test sends). Order is the order they ran in.
WHAT = {
    "T1a churn mild": ("T1a", "4 participants come and go"),
    "T2a pool 7": ("T2a", "7 participants held"),
    "T2b pool 11": ("T2b", "11 participants held"),
    "T3 sedp churn": ("T3", "3 participants x 20 endpoints, churned"),
    "T5 malformed disc": ("T5", "malformed and oversize discovery, 20/s"),
    "T6 guid restart": ("T6", "a peer restarts with its old GUID, 6 times"),
    "T2c pool 25": ("T2c", "25 participants held"),
    "T1b churn aggressive": ("T1b", "12 participants come and go"),
    "T7 service port": ("T7", "8 stuck TCP clients on the MIB"),
    "T4a info_ts sweep": ("T4a", "valid RTPS datagrams, 200 to 5000/s"),
    "T4b junk sweep": ("T4b", "junk datagrams, 1000 to 5000/s"),
    "T4c frag (MIB)": ("T4c", "IP fragments at the MIB only"),
}
VOID_BELOW_S = 20  # the cut-short T4 runs lasted 10 to 17 s


def p95(values):
    """Nearest rank."""
    s = sorted(values)
    return s[math.ceil(0.95 * len(s)) - 1]


def window_row(label, what, start_iso, pings, announces):
    rtts = [float(r["rtt_ms"]) for r in pings if r["ok"] == "1"]
    lost = len(pings) - len(rtts)
    gaps = [b - a for a, b in zip(announces, announces[1:])]
    return {
        "test": label, "what": what, "start_local": start_iso[:19], "pings": len(pings),
        "lost": lost, "loss_pct": round(100 * lost / len(pings), 1),
        "rtt_median_ms": round(statistics.median(rtts), 2), "rtt_p95_ms": round(p95(rtts), 2),
        "rtt_max_ms": round(max(rtts), 2),
        "longest_announce_gap_s": round(max(gaps), 2) if gaps else "",
    }


def from_logs(run_json, ping_csv, spdp_csv):
    run = json.load(open(run_json))
    ping = [r for r in csv.DictReader(open(ping_csv)) if r["label"] == "hmi"]
    spdp = [float(r["epoch"]) for r in csv.DictReader(open(spdp_csv)) if r["label"] == "hmi"]
    tests = [r for r in run["records"] if r["ping_loss"]["hmi"]["n"] >= VOID_BELOW_S or
             not r["test"].startswith("T4")]

    # Baseline: from the logger's last restart (a gap of over 30 s in its pings) to the first test.
    first = tests[0]["t0"]
    t = [float(r["epoch"]) for r in ping]
    restart = max((b for a, b in zip(t, t[1:]) if b - a > 30 and b < first), default=t[0])
    rows = [window_row("Baseline", "no test traffic",
                       next(r["iso"] for r in ping if float(r["epoch"]) >= restart),
                       [r for r in ping if restart <= float(r["epoch"]) < first],
                       [e for e in spdp if restart <= e < first])]
    for rec in tests:
        label, what = WHAT[rec["test"]]
        # The runner's JSON has each test's start and how many pings it counted, not its end:
        # the window is that many pings from the start.
        win = [r for r in ping if float(r["epoch"]) >= rec["t0"]][:rec["ping_loss"]["hmi"]["n"]]
        t0, t1 = rec["t0"], float(win[-1]["epoch"])
        row = window_row(label, what, rec["t0_iso"], win, [e for e in spdp if t0 <= e <= t1])
        # The window must reproduce the runner's own loss figure, or it is the wrong window.
        assert abs(row["lost"] / row["pings"] - rec["ping_loss"]["hmi"]["loss"]) < 1e-9, label
        rows.append(row)
    with open(CSV, "w", newline="") as f:
        w = csv.DictWriter(f, fieldnames=FIELDS)
        w.writeheader()
        w.writerows(rows)
    print("wrote", CSV.name, len(rows), "rows")


def figure(style_dir):
    sys.path.insert(0, style_dir)
    import alex_style as ax
    import matplotlib.pyplot as plt

    rows = list(csv.DictReader(open(CSV)))
    worst = max(rows, key=lambda r: int(r["lost"]))
    labels = [f'{r["test"]}  {r["what"]}' for r in rows]
    ax.use("dark")
    fig, a = plt.subplots(figsize=(9.2, 5.4))
    ax.bars(a, labels, [round(float(r["rtt_p95_ms"]), 1) for r in rows],
            highlight=labels[rows.index(worst)], unit=" ms",
            xlabel="Ping round trip to the HMI, 95th percentile, ms",
            ylabel="Test, in the order run")
    a.set_xlim(0, 1.15 * max(float(r["rtt_p95_ms"]) for r in rows))
    ax.title(a, "HMI ping under each stress test, deployed build",
             f'One ping a second from the chair\'s Jetson, 2026-12-02. Red: the only test with '
             f'lost pings ({worst["lost"]} of {worst["pings"]}).')
    fig.tight_layout()
    ax.save(fig, OUT / "hmi-ping-stress-before.png", dpi=160)
    print("wrote hmi-ping-stress-before.png")


if __name__ == "__main__":
    if "--from-logs" in sys.argv:
        i = sys.argv.index("--from-logs")
        from_logs(*sys.argv[i + 1:i + 4])
    figure(sys.argv[1])
