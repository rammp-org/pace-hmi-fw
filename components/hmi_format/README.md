# hmi_format

Pure text formatting for the screens: it turns a value into the text a label shows.

It has no LVGL and no state. The UI task hands the text to its label (CS-UI-03). The code
moved here from `main/` (docs/plans/refactor2.md step 3) and still prints the same bytes, as the tests
below show.

## Requirements

| ID | Requirement | Tests |
| --- | --- | --- |
| REQ-FMT-01 | A speed in m/s reads as tenths of a mph: rounded to nearest and clamped to 0..`SPEED_MAX_TENTHS` (9.9 mph). NaN, an infinity or a value <= 0 reads 0. The label shows `N.N`. | FMT-001, FMT-002, FMT-018, FMT-019 |
| REQ-FMT-02 | A stepper row's raw value reads with `decimals` digits after the point and the sign put back by hand (-5 with 1 decimal reads `-0.5`). The unit follows tight against the number. A named row reads its name while the value is in range. | FMT-003..FMT-006, FMT-015, FMT-016, FMT-021 |
| REQ-FMT-03 | Every text is cut like `snprintf` cuts it: at most size - 1 characters, always terminated, and a zero-size buffer is never written. | FMT-007, FMT-008, FMT-017, FMT-116 |
| REQ-FMT-04 | A seat value reads number, space, unit (`12.6 deg`). It reads `--` while unknown (`VALUE_UNKNOWN`). | FMT-009, FMT-015 |
| REQ-FMT-05 | The seat adjustment page has two texts. The reading is the number with `°` on a `deg` axis, or `--`. The footer is `of 90.0°` on a `deg` axis and `of 250.0 mm` otherwise. | FMT-010, FMT-015 |
| REQ-FMT-06 | A clock is plausible from 2025 on (`tm_year >= 125`). It reads `HH:MM`, `%02d:%02d`. | FMT-011, FMT-012, FMT-019, FMT-020 |
| REQ-FMT-07 | The TopBar link reads `BT · WI-FI` on WiFi and `BT · ETH` on anything else. | FMT-013, FMT-020 |
| REQ-FMT-08 | The diagnostics rate reads `N.N Hz - Live` from tenths of a Hz. N and the digit after the point are the integer quotient and remainder by 10, so -15 reads `-1.-5`. | FMT-014, FMT-019 |
| REQ-FMT-09 | Each text is byte for byte what the code drew before the move, when it printed with LVGL's own `lv_snprintf`. | FMT-001..FMT-020 |
| REQ-FMT-10 | RETIRED 2026-12-28. Was the About screen's texts, a screen this firmware does not have. | |
| REQ-FMT-11 | RETIRED 2026-12-28. Was the Firmware update screen's texts, a screen this firmware does not have. | |
| REQ-FMT-12 | Internet. The signal reads `N dBm`, or `--` with no RSSI. A network row's signal reads `N dBm`, with `open  ` in front when the network has no password. | FMT-109, FMT-110, FMT-115 |
| REQ-FMT-14 | Battery. A finite percentage (0..1) reads `N%`, rounded and clamped to 0..100. Without one, a finite voltage reads `N.N V`. With neither, nothing is drawn. The level is low from 0 up to 20, without 20. | FMT-201, FMT-202 |
| REQ-FMT-15 | Motor rows. The short name is `OFF` offline, else `DIS`, `ARM`, `STP`, `HLD`, `F` and the fault code, or `?` and the number of an unknown state. | FMT-203, FMT-204 |
| REQ-FMT-13 | Each REQ-FMT-12 text is byte for byte what the code drew before the move, when it printed with fmt (espp's `format.hpp`), and each header's buffer size holds its longest text. | FMT-109, FMT-110, FMT-115, FMT-116 |

Preconditions, the same as before the move. The old code has undefined behaviour outside them,
and no caller goes there:
- `stepper_format` is never given `VALUE_UNKNOWN` (`INT32_MIN`). Every caller draws `--` for it
  first.
- `decimals` is at most `MAX_DECIMALS` (9). The tables use at most 2.

## Interface

| Header | What |
| --- | --- |
| `hmi_format/speed.hpp` | `speed_display_tenths`, `speed_text`, `MPH_PER_MPS`, `SPEED_MAX_TENTHS` |
| `hmi_format/stepper.hpp` | `StepperSpec`, `stepper_format`, `seat_format`, `seat_reading_text`, `seat_range_text`, `VALUE_UNKNOWN` |
| `hmi_format/topbar.hpp` | `clock_plausible`, `clock_text`, `Link`, `link_text` |
| `hmi_format/battery.hpp` | `battery_text`, `battery_low`, `BATTERY_NO_PERCENT`, `BATTERY_UNKNOWN` |
| `hmi_format/motor.hpp` | `MotorState`, `motor_state_text` |
| `hmi_format/diag.hpp` | `diag_rate_text` |
| `hmi_format/net.hpp` | `signal_text`, `net_row_signal_text` |

Each formatter writes into a caller's `std::span<char>`. A `char[N]` converts to it, so
`stepper_format(spec, raw, text)` fills `char text[24]`. `src/text_writer.hpp` fills the
buffer the way `snprintf` does. There is no printf, no varargs and no allocation, except that
`battery_text` calls `snprintf` itself, for its `%.1f`.
`net.hpp` names the buffer size that holds each longest text (`SIGNAL_TEXT_SIZE`, ...), so a
caller that uses it never cuts.

## Tasks and dependencies

- Tasks: none. The functions are pure. The UI task calls them, and `speed_display_tenths` also
  runs in the RTPS receive callback.
- Dependencies: the C++ standard library only. `main` requires the component
  (`PRIV_REQUIRES hmi_format`).
- `main` keeps the glue. `link_text(NetLink)` maps NetLink to `Link`. A `static_assert` in
  `main.cpp` keeps `MPH_PER_MPS` and `SPEED_MAX_TENTHS` equal to the shared spec's
  `rammp::kMphPerMps` and `rammp::kSpeedMaxTenths`.

```mermaid
flowchart LR
  subgraph ui[UI task]
    obs[observers in main/] -->|value| fmt[hmi_format]
    fmt -->|text in caller's buffer| obs
    obs -->|lv_label_set_text| lvgl[LVGL label]
  end
  rx[RTPS receive callback] -->|MibStatus.speed| fmt
```

## Tests

`test/` is the host L1 app, `L1-FMT` in `tests/manifest.d/hmi_format.yaml`. Run
`make test` or `make coverage` here, or `python tests/run.py run L1-FMT`.

- `goldens.hpp` holds the golden tables, recorded from the pre-move code. It is frozen: a
  failing row means the code under test changed behaviour.
- `legacy_format.cpp` holds verbatim copies of the pre-move functions, each with its source
  lines. They are linked against LVGL's real `lv_sprintf_builtin.c`
  (`CONFIG_LV_USE_BUILTIN_SPRINTF=1` in the firmware), so the goldens hold LVGL's bytes, not
  glibc's.
- FMT-015..FMT-021 compare the component with those copies over wide sweeps.
- The Internet helpers have the same three parts: `goldens_screens.hpp` (frozen),
  `legacy_screens.cpp` (the verbatim pre-move copies, printing with fmt from espp's
  `format.hpp` as `main/` did), and `test_screens.cpp` (FMT-109, 110, 115, 116) through the
  seam `subject_screens.hpp`.
- FMT-101..108 and 111..114 belonged to the About and Firmware update screens, which this
  firmware does not have. Their numbers are not reused.

## Hardware findings

None: the component has no hardware.
