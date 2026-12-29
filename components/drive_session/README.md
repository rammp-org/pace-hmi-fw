# drive_session

When the HMI asks the MIB to drive, to stop and for push assist, what it shows for the answer, and
when the stick may drive. Safety-relevant (CS-SAF-01).

- `drive_session/drive_session.hpp`: `hmi::drive::DriveSession`, the logic and its deadlines.
- `drive_session/drive_host.hpp`: `hmi::drive::DriveHost`, what it asks of the rest of the firmware
  (`MainDriveHost` in `main/main.cpp`).
- `drive_session/mib_view.hpp`: `hmi::drive::MibView`, what is known of the MIB, and whether that is
  ready to drive, ready for the seat, driving, or a mode of its own.

No LVGL, no ESP-IDF, no RTPS stack here, so all of it runs on the PC.

```mermaid
stateDiagram-v2
  [*] --> Locked
  Locked --> Asking: hold completes, MCB ready / ENABLE
  Locked --> Locked: hold completes, MCB not ready / refused
  Asking --> Asking: 750 ms, no ENABLED / not granted
  Asking --> Locked: 2 s, no ENABLED / DISABLE
  Asking --> Unlocked: MIB drives
  Locked --> Unlocked: MIB drives, unasked
  Unlocked --> Stopping: exit hold or menu key / DISABLE
  Stopping --> Unlocked: 750 ms, still driving / exit refused
  Stopping --> Locked: MIB stopped
  Unlocked --> Locked: MIB stopped or link lost / says why
```

The MIB decides in every one of these: the HMI asks, and shows what `MibStatus` says.

## Requirements

What v6.1.0-alpha does, moved here without a change. They describe the release; they are not a
reviewed safety specification.

| ID | Requirement | Tests |
| --- | --- | --- |
| REQ-DRV-01 | The HMI unlocks only when the MIB says it drives (ENABLED or SHARED, live link), asked or not, and locks as soon as it stops saying so. | DRV-001, 002, 011, 015, 016 |
| REQ-DRV-02 | Asking sends ENABLE once, only to a MIB that is ready: live link, no e-stop, IDLE, ENABLED or SHARED. Otherwise it is refused on the spot. | DRV-001, 002, 011, 012, 030 |
| REQ-DRV-03 | From the request on, the stick drives only once it has been let go. | DRV-001, 011 |
| REQ-DRV-04 | A request with no ENABLED is reported at 750 ms and withdrawn with DISABLE at 2 s. | DRV-001, 003, 014 |
| REQ-DRV-05 | The stick's gate is open only while unlocked, on the Drive screen, with the menu shut. The seat's only on SeatControlScreen, with the menu shut and the MIB ready and IDLE. | DRV-001, 013, 022, 026 |
| REQ-DRV-06 | A stop that was not asked for says why: the MIB, or the link. A MIB mode has its own banner instead. | DRV-001, 015 to 018 |
| REQ-DRV-07 | Asking to stop sends DISABLE and leaves the screen up until the MIB has stopped. Still driving at 750 ms: said once. | DRV-001, 003, 018, 019 |
| REQ-DRV-08 | The menu key while driving asks to stop, once, and opens the menu after the stop. | DRV-001, 020, 027 |
| REQ-DRV-09 | Locking cancels an unlock's pending way to the Drive screen. | DRV-001, 021 |
| REQ-DRV-10 | A seat screen without a ready MCB goes home and says why. | DRV-001, 022 |
| REQ-DRV-11 | Push assist is asked for with a DISABLE that carries `push_assist`, and left only through the MIB: a plain DISABLE, repeated every 500 ms while its input lasts. No answer in 750 ms is a refusal. | DRV-001, 003, 023 to 025 |

## Tests

`make -C components/drive_session/test test`, or `python3 tests/run.py run L1-DRV`.

`test/legacy_drive.cpp` is the release's own drive logic, copied verbatim, with stand-ins for the
screens and the network. DRV-001 to DRV-003 run it beside this component with the same user, MIB
and clock (1.5 million random steps, every pair of operations in every pair of MIB states, every
window to the microsecond) and compare all that comes out. A deliberate change of behaviour makes
them fail: change the copy with it, and say why there.
