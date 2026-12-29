# feedback

The user's haptic and sound cues. Namespace `hmi::feedback`. Moved out of `main.cpp`;
`init_cues` in `main.cpp` joins it to the board's speaker and to LVGL.

| Header | What |
| --- | --- |
| `haptics.hpp` | `Haptics`: the DRV2605 (the motor on the PCB's JST connector): `play`, and `status`/`play_click` for the self test |
| `click_sound.hpp` | `ClickSound`: the click and the refusal's double click. The speaker, the clock and the timer come in through its `Config`, so it calls no `lv_*` |
| `da7280.hpp` | `espp::Da7280`, the DA7280 haptic driver (DRO mode), header-only |
| `da7280_bench.hpp` | The DA7280 register probe and functional test that `app_main` runs at every boot |

## Requirements (as in v6.1.0-alpha)

| ID | Requirement | Cases |
| --- | --- | --- |
| REQ-FBK-01 | The click is the WAV file without its 44-byte header; a shorter file is refused and every sound stays silent | FBK-001..004 |
| REQ-FBK-02 | Sounds off silences the click and the refusal, never a warning | FBK-005, FBK-006 |
| REQ-FBK-03 | A refusal is two clicks, 110 ms apart | FBK-007 |
| REQ-FBK-04 | A refusal within 400 ms of the last one is dropped | FBK-008, FBK-009 |

FBK-010 compares the whole class with the release's code. The haptics have no host test: the
bench checks them.

## Tasks

None of its own. As in the release, `play_click` also runs on the touch task, and
`play_refusal(true)` under `lvgl_mutex` from an RTPS handler.
