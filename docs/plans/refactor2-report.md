# Report: the refactor from v6.1.0-alpha

For the firmware's owner. The plan, its decisions and every test run are in [refactor2.md](refactor2.md).

## Result

`dev_refactor2` is v6.1.0-alpha (534f55f) with the October refactor's structure. `main.cpp` went
from 7,185 lines to 2,482. `main` was not touched.

No difference was found that a user, the MIB or the RTPS spec would see:

| Compared with the release | Result |
| --- | --- |
| The whole firmware on the PC, 62 sessions: every frame, message, sound and file at the same simulated microsecond | 62 of 62 the same |
| On the Tab5 with a simulated MIB, 13 scenarios | 13 of 13 the same |
| On the Tab5 for about 38 minutes: 6 rounds and 7 self tests | Same behaviour within the release's own spread, same memory, no reboot |
| On the Tab5 with the real MIB, 20 steps, motors disconnected | 20 of 20 the same. One banner's text depended on when the bench let go of the stick; on the PC both change it at the same moment |

espp 1.5.1, ESP-IDF 6.0, the rammp-rtps version, the partition table and the stored files' formats are
the release's. Two things changed on purpose: the log capture fix (#56), and the board example's
page and unused `sample_ui` files are gone (the page was never shown).

The real MIB needed two bench aids. Its firmware does not finish starting when nothing on its CAN bus
answers, so its CAN heartbeat ran at 200 ms instead of 100. It also refuses to drive without its wheel
drive boards, so the PC stood in for them. The MIB has its unmodified firmware (47c9891) again.

## What still needs a person

1. **A short check by hand**, on the chair or the bench: the physical stick, its button, the
   e-stop switch, sound, vibration, and WiFi. No test here reaches them, or real motors.
2. **Draft #69, the log capture fix for `main`.** The release can write one byte past the log
   buffer and crash the board at boot. `dev_refactor2` has the fix already (#56). #69 has nothing
   else in it and stays a draft for your review.
3. **The MIB's start-up.** With no drive answering on CAN, MIB firmware 47c9891 stops in INIT and never
   starts RTPS: each heartbeat waits about 101 ms for an answer and the next is due after 100 ms, so
   the leg start-up never gets the bus. A chair whose CAN bus is cut at power-on would
   probably do the same (not tested).
4. **The hazards below.** The release has them, so this has them too.

## Hazards the release still has

Kept on purpose (decision 1). The numbers are October's. Each was checked again in this code on
2026-12-29. October's fixes are on `dev_ai_rc`, but they are written for the October code and
need re-deriving here.

| # | What happens | Where | October's fix |
| --- | --- | --- | --- |
| H1 | If the MIB says ENABLED and the HMI never asked, the HMI unlocks and opens Drive a second later. The stick is then live at once: "let go of the stick first" applies only when the HMI asked | `DriveSession::follow_mib`, `unlock` | C1 |
| H5 | When driving stops by itself, or the link is lost, no DISABLE is sent. The last request kept is still ENABLE, and tapping a drive profile the next time Drive is up sends it again | `DriveSession::chair_stopped`, `republish` | C1 |
| H6 | Drive and seat requests are sent once, best effort. A lost DISABLE is not repeated: the screen says EXIT REFUSED and the user has to try again | `DriveSession::ask`, `seat_request` | C1 |
| H2 | Nothing checks the board before it may drive, and no DISABLE is sent at boot | `app_main` | C3 |
| H3 | A broken stick wire can read as full deflection: voltages are never checked for being possible, and a saved calibration has no upper limit | `StickPipeline::cycle`, `cal_record.cpp` | C2, plus an electrical change for the 0 V case |
| H9 | If the ADC fails, the HMI stops sending the stick rather than sending it centred, and shows nothing. The MIB's own timeout stops the chair | `StickPipeline::cycle` | C2 |
| H4 | Only the UI task closes the stick's gate. If the UI hangs while driving, the stick stays live | `DriveSession::update_stick_gate` | C4 |
| H11 | No task watchdog watches the UI or the stick task | none | C4 |
| H8 | A very large seat value from the MIB overflows when it is converted (NaN and infinity are caught). For a seat value it does not know, the HMI steps from the axis's minimum | `rammp::seat_raw`, `seat_step` | Seat gate |
| H10 | Seat buttons do not check that the MIB is ready for them | `seat_request` | Seat gate |
| H7 | Any RTPS peer can start a self test, also while driving. Its results cover the screen and block the hold that stops driving, while the stick stays live | `rtps_comms_on_selftest_run` | none |
| H14 | A stick-button press waits for the screen to finish drawing (up to about 100 ms) before it is sent | `stick_button_edge` | none |
| H15 | The side button works before the screens are fully built. A press in that moment can corrupt LVGL | `init_sound_and_button` | none |
| H16 | Three tasks can play a sound at once through a buffer made for one | `M5StackTab5::play_audio` | none |

Better than in October: the reset reason is now in the log at boot (H12), the stick task runs at
priority 20, and a push held while asking to drive no longer moves the chair (part of H10).

Suggested order, as in October: C1 with C3, then C4, C2, and the seat gate.
