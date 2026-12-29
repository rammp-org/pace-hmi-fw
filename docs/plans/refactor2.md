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
| 0 | Back up both boards; HMI, MIB and simulator work on the bench | done |
| 1 | The comparison: reference against refactor. On the PC, the whole firmware (`tests/host/app`); on the bench, `parity.py` | done |
| 2 | Host tests and CI checks from the October work | done |
| 3 | Low-risk components: settings, storage, calibration, formatting, feedback, logs, board | done except the board |
| 4 | Network: RTPS, Ethernet/WiFi, service link, e-stop link | done |
| 5 | Screens | done; Internet Settings stays in `main/internet_ui.cpp` |
| 6 | Stick, then the drive logic, re-derived from the release | done |
| 7 | `main.cpp` clean-up, docs, soak, real MIB, report | done: `main.cpp` went from 7,185 lines to 2,482, and [the report](refactor2-report.md) |

## Bench rules

- `tools/bench/parity.py` drives the stick, so it runs only on an isolated network: the HMI, the
  MIB and the PC, no uplink. On 2026-12-28 the bench router was found bridged to a provider's
  public hotspot network; it was reset on 2026-12-29 and has no uplink since.
- The simulator and the real MIB never run together. The MIB waits in its bootloader meanwhile.
- Drive and seat requests go to the real MIB only with its motors disconnected. The owner confirmed
  that on 2026-12-29.

## Decided unattended

| Date | Decision | Why | To undo |
| --- | --- | --- | --- |
| 2026-12-28 | The old MIB flash is backed up and the MIB waits in its bootloader | Its DHCP server was offering addresses on a public network | Reset the MIB |
| 2026-12-28 | October's tests for the About and Firmware update texts are left out | Those screens never shipped | Take them from `dev_ai_rc` |
| 2026-12-28 | SET-054's expected value was recorded again, from the release's `settings.cpp` | The test builds its input from the setting names, and the release has 13, not 11 | |
| 2026-12-28 | `settings.cpp` enters the coverage baseline at 67.9 % of branches; new code needs 70 % | Old code, moved unchanged | Add cases |
| 2026-12-28 | The calibration files enter the coverage baseline below the 100 % of branches that safety code needs: `cal_record.cpp` 73.75, `cal_run.cpp` 93.55, `main/joystick_cal.cpp` 62.88 | In the component, every branch missed is an exception path or a `switch` on a value outside its enum. The view in `main` is old code: 12 of its 95 other branches have no case | Add cases for the view |
| 2026-12-28 | The calibration component is October's from 3a21368, before hazard fix C2 | C2 rejects files the release accepts | Take it from `dev_ai_rc` |
| 2026-12-29 | A whole-firmware comparison on the PC (`tests/host/app`), as a CI job of its own and not a `tests/run.py` entry (TS-DEF-03) | The bench is not isolated yet, and this lets every step be compared unattended: e-stop, stick, touch and link failures included. It compares two trees, which the runner has no form for | Remove the job and the folder |
| 2026-12-29 | Internet Settings stays in `main/internet_ui.cpp` | It is a file of its own with a small interface already, it is tied to the network worker threads, and no test covers WiFi on hardware | Move it like the other screens |
| 2026-12-29 | The board example's page and task are gone, and the unused `main/sample_ui_*` files | The page was never shown: a label, two lines and two orientation filters, redrawn every 20 ms. The task keeps the readings the self test uses. One line stays in its place, because the redraw kept LVGL's refresh timer awake: without it the UI's timing moves by up to 7 ms | Revert the commit |
| 2026-12-29 | The coverage tool leaves out exception paths, and `stick` and `drive_session` are measured without the sanitizers (CI runs them both ways) | CODING_SPEC CS-SAF-05 measures branches that way. The figures above were taken before this | Revert the commit |

## Bench results

| Date | Compared with v6.1.0-alpha | Result |
| --- | --- | --- |
| 2026-12-29 | a39286d (step 4 and the first screens), bench images, simulated MIB | 13 of 13 scenarios the same |
| 2026-12-29 | 878657b (every screen), bench images, simulated MIB | 11 of 13 scenarios the same. The other two are the release's own spread: link loss to a centred stick took 2,012 ms against 2,195 (see the next row), and half a turn of twist read 0.4928 against 0.4927. Repeated, the release gives 0.4928 and 0.4927 (6 and 1 of 7 runs), and so does the refactor (11 and 3 of 14) |
| 2026-12-29 | Link loss to a centred stick, 20 tries each, from the MIB's last message | Release 2,001-2,236 ms, refactor 1,993-2,244 ms |
| 2026-12-29 | a44486c (the stick), bench images, simulated MIB | 12 of 13 scenarios the same; the 13th is the twist reading above |
| 2026-12-29 | e2d76e3 (the drive session), bench images, simulated MIB | 11 of 13 scenarios the same; the other two are the twist reading and the link-loss spread above (2,002 ms against 2,195) |
| 2026-12-29 | 6e2d0cb (`app_main` in steps), bench images, simulated MIB | 13 of 13 scenarios the same |
| 2026-12-29 | Soak: 6 rounds of the 13 scenarios and 7 self tests on each image, no reboot in about 38 minutes | Release 11, 12, 12, 12, 13, 11 of 13; refactor 13, 12, 12, 13, 12, 12. The misses are the twist reading and the link-loss spread above, and one missed menu tap on the release. Both images failed one self test each, on stick noise only (`joy.y_noise`, limit 30 mV: release 43, refactor 50) |
| 2026-12-29 | Memory in the soak, steady after round 1 (release, refactor) | Internal RAM free 96 and 96 KB (lowest 88 and 87); DMA lowest 55,235 and 55,059 B; PSRAM free 26,345 and 26,347 KB; stack left: LVGL 7,828 and 7,832, ADC 6,612 and 6,588, RTPS 4,008 and 3,784 B |
| 2026-12-29 | Real MIB (47c9891, CAN heartbeat period 200 ms instead of 100, motors disconnected, the PC standing in for the two wheel drive boards), bench images, 20 steps: driving, profiles, both ways to stop, seat, the MIB resetting mid-drive, the drive boards going silent mid-drive | 20 of 20 steps end the same, and the MIB logs the same requests. One screen differed: after the MIB's reset the release said DRIVING STOPPED and the refactor DRIVE REFUSED. That depends on when the stick is let go (next row) |
| 2026-12-29 | On the PC: the link is lost while driving with the stick forward, and the stick is let go 1.50 to 3.00 s later, in steps of 20 ms | 76 of 76 the same. Both say DRIVING STOPPED first and DRIVE REFUSED about 60 ms later if the stick is still forward |

Not covered: WiFi, real wheel drive boards and motors, and the physical stick, button, e-stop switch,
sound and vibration.

## Found in the release

| What | Evidence | State |
| --- | --- | --- |
| The log capture can write one byte past its heap buffer, which can crash the board at boot | `log_capture_start` uses `funopen`; `__bufio_put` in the v6.1.0-alpha image stores before it checks for room. October saw it once in 51 boots and fixed it in 9f493eb | Fixed on `dev_refactor2` in #56. The same fix for `main` is draft #69, which the owner reviews and merges |
| If the link is lost while the stick is held forward, "DRIVING STOPPED" is replaced by "DRIVE REFUSED" after about 60 ms, so the user does not see that driving stopped by itself | The sweep on the PC, above. The stick still being forward counts as a new push (`entry_refusal_poll`) | Kept as it is |
