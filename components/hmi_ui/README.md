# hmi_ui

The screens' views: the LVGL code that has moved out of `main/`, one class per screen or
reusable part. The logic behind a view is in `hmi_models` or `hmi_format`, which have no LVGL
and are tested on the host.

| Header | What |
| --- | --- |
| `hmi_ui/button_grid.hpp` | `ButtonGrid`: a page of buttons the joystick walks (the seat pages, the PIN pad). The walk is `grid_step` in `hmi_models` |
| `hmi_ui/bench_pin_view.hpp` | `BenchPinView`: the PIN screen in front of the bench tools. The entry is `PinModel` in `hmi_models` |
| `hmi_ui/fn.hpp` | `Fn`: a callback in a view's `Config`, a plain function or a bound method, with no allocation |

## Rules

- Everything here runs on the UI task, or in `app_main` before that task starts.
- A view gets what it needs through its `Config`. It does not reach into `main`.
- Dependencies: `lvgl`, `ui` (the SquareLine export) and `hmi_models`.
- Nothing here commands motion. The seat page's requests stay in `main`.

## Tests

The models are host tested (`L1-MOD`). The views are compared with the release on the board
(`tools/bench/parity.py`, scenario `walk`).
