# settings

The user settings that survive a reboot: one spec table (`settings_spec.h`), the values in RAM,
and `/storage/settings.txt`. `settings_load` reads the file once at boot; a setter saves the
whole file when a value changes. The code moved here from `main/` unchanged (CS-LAY-01).

## Requirements

| ID | Requirement | Tests |
| --- | --- | --- |
| REQ-SET-01 | Every parameter starts at its table default. `settings_get` of a parameter outside the table is 0. | SET-003, SET-005 |
| REQ-SET-02 | `settings_load` reads "key value" pairs. A known key's value is clamped to its range, and an unknown key followed by a number is skipped. The first value that is not a number stops the load. A missing file keeps the values. | SET-020..SET-054 |
| REQ-SET-03 | `settings_set` clamps to the range and writes the whole file only when the value changed. A parameter outside the table is ignored. | SET-004, SET-006, SET-010..SET-014 |
| REQ-SET-04 | The table's order and ranges stay as released: the file and the screens depend on them. | SET-001, SET-002 |

## Interface

| Header | What |
| --- | --- |
| `settings.hpp` | `settings_load`, `settings_get`, `settings_set`, the theme and brightness helpers |
| `settings_spec.h` | `SETTINGS_PARAM_TABLE`, `SETTINGS_PAGE_TABLE`, `SETTINGS_PARAM_*` and the ranges |

- Tasks: none of its own. Any task may call it; a mutex guards the values and the save.
- Dependencies (private): `storage`, espp `logger`.

## Tests

`tests/host/settings` (`L1-SET`) builds `settings.cpp` against a fake `storage`. Its expected
values were recorded from v6.1.0-alpha's file, before the move. A case that says "today" pins
behaviour as it is, not as it should be.
