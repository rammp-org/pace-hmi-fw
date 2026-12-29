# stick

The stick, from the three pots' raw millivolts to what goes to the chair. Safety-relevant
(CS-SAF-01): it makes the drive command.

- `stick/stick_pipeline.hpp`: `hmi::stick::StickPipeline`, one cycle of the stick task: the
  calibrated position, the mounting, the keypad key, the drive command, the seat command.
- `stick/button_edges.hpp`: `hmi::stick::ButtonEdges`, what a press and a release of the stick
  button mean.

The stick task in `main/main.cpp` owns the pipeline. It does the ADC reads, the averaging and the
33 ms schedule, and gives the pipeline the rest of the firmware as an `Io` object (`StickIo`).
No LVGL, no ESP-IDF, no RTPS here, so all of it runs on the PC.

## Requirements

What v6.1.0-alpha does, moved here without a change. They describe the release; they are not a
reviewed safety specification.

| ID | Requirement | Tests |
| --- | --- | --- |
| REQ-STK-01 | Raw millivolts map to [-1, 1] per axis: X/Y with one circular dead zone, vertical inverted (+y up), twist on its own range. A corner is no faster than straight ahead. A new calibration is used from the sample it arrives with. | STK-001, 002, 020, 021 |
| REQ-STK-02 | The axes swap first, then mirror. Twist is untouched. | STK-001, 002, 030 |
| REQ-STK-03 | The key follows the larger axis with a Schmitt trigger set by the sensitivity (1 to 10, clamped). A calibration run lets it go, a remote key overrides it, a new key is latched. | STK-001, 002, 012, 031 to 033 |
| REQ-STK-04 | A push that begins in a mode it ends moves no focus until the stick is let go. | STK-001, 019 |
| REQ-STK-05 | The drive command is the stick only while the gate is open, no calibration runs, and the stick has been centred since the request to drive. Otherwise it is centred. In AUTONOMOUS it is always the stick. | STK-001, 002, 010 to 013 |
| REQ-STK-06 | A cycle with a failed read publishes nothing: the MIB stops the chair on a silent stick. | STK-001, 014 |
| REQ-STK-07 | The seat topic gets the stick while it is the target, then ten centred samples. Going from one seat topic to the other centres the first. A calibration run stops it. | STK-001, 015 to 017 |
| REQ-STK-08 | PUSH_ASSIST ends on the input that starts driving, and the other one is refused. | STK-001, 018 |
| REQ-STK-09 | A press under 500 ms selects on its release, unless it began in a mode it ends. The counter ignores a press within 30 ms of the last counted one; nothing else is debounced. | STK-003, 040 to 042 |

## Tests

`make -C components/stick/test test`, or `python3 tests/run.py run L1-STK`.

`test/legacy_stick.cpp` is the release's own cycle and button handling, copied verbatim. STK-001 to
STK-004 run it beside this component on the same inputs (a million random cycles, 41,472 set
ones, 200,000 button edges, reads that are not numbers) and compare everything that comes out,
bit for bit. A deliberate change of behaviour makes them fail: change the copy with it, and say
why there.
