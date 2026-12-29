# Plan: the refactor, restarted from v6.1.0-alpha

Status: approved by the owner on 2026-12-28; unattended until the owner says otherwise.
Integration branch: `dev_refactor2`, from tag `v6.1.0-alpha` (534f55f). `main` is never changed.

## Goal

The structure of the October refactor (`dev_ai_rc`, 70ddc66) with the features of
v6.1.0-alpha, and no difference that a user, the MIB or an RTPS peer can see.

## Owner decisions (2026-12-28)

| # | Decision |
| --- | --- |
| 1 | The hazard fixes C1-C4 and the seat gate stay out. They are behaviour changes and come later, as their own PRs. This plan's report lists which hazards the release still has |
| 2 | The real MIB may be used unattended, with motor power unplugged (deviation from AI-UNA-02) |
| 3 | The agent may open PRs into `dev_refactor2` and merge them (deviation from AI-UNA-01/02). Nothing goes to `main` |
| 4 | Questions do not block: take the reversible option, log it below, go on |

## Rules for every step

- One concern per PR, code moved before it is changed. No behaviour change.
- Not changed: espp 1.5.1 and `dependencies.lock`, ESP-IDF 6.0, the rammp-rtps pin, the
  partition table, the stored files' formats.
- Merge only when the build, the host tests and the comparison with the reference pass.
- Left out: the October screens that never shipped (GitHub update, About), and the islands and
  channels rework (CS-OWN), which changes timing. Both are recorded, not done.

## Steps

| # | Step | State |
| --- | --- | --- |
| 0 | Back up both boards; HMI, MIB and simulator work on the bench | in progress |
| 1 | The comparison: reference against refactor on RTPS, screens, settings, updates | in progress |
| 2 | Host tests and CI checks from the October work | |
| 3 | Low-risk components: settings, storage, calibration, formatting, feedback, logs, board | |
| 4 | Network: RTPS, Ethernet/WiFi, service link, e-stop link | |
| 5 | Screens | |
| 6 | Stick, then the drive logic, re-derived from the release | |
| 7 | `main.cpp` clean-up, docs, soak, real MIB, report | |

## Bench rules

- `tools/bench/parity.py` drives the stick, so it runs only on an isolated network: the HMI, the
  MIB and the PC, no uplink. On 2026-12-28 the bench router was found bridged to a provider's
  public hotspot network; nothing that drives runs until that link is unplugged.
- The simulator and the real MIB never run together. The MIB waits in its bootloader meanwhile.
- No drive or seat request goes to the real MIB until the owner confirms that motor power is
  unplugged.

## Decided unattended

None yet.
