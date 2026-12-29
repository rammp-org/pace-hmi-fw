# hmi_ui

The screens' views: the LVGL code that has moved out of `main/`, one class per screen or
reusable part. The logic behind a view is in `hmi_models` or `hmi_format`, which have no LVGL
and are tested on the host.

| Header | What |
| --- | --- |
| `hmi_ui/button_grid.hpp` | `ButtonGrid`: a page of buttons the joystick walks (the seat pages, the PIN pad). The walk is `grid_step` in `hmi_models` |
| `hmi_ui/seat_view.hpp` | `SeatView`: the seat screen's function buttons and its adjustment page |
| `hmi_ui/nav_port.hpp` | `NavPort`: what a view may ask of navigation |
| `hmi_ui/nav_view.hpp` | `NavView`: the burger menu on every screen, and the stick's cursor |
| `hmi_ui/on_demand_screens.hpp` | `OnDemandScreens`: Settings, Skunk Works and Diagnostics, built when opened and destroyed once left |
| `hmi_ui/seat_control_view.hpp` | `SeatControlView`: the stick straight to the seat or the swivel |
| `hmi_ui/settings_view.hpp` | `SettingsView`: the settings and actuators pages, and their -/+ rows |
| `hmi_ui/motor_rows.hpp` | `MotorRows`: the actuators page's motor rows, and their hold-to-run jog |
| `hmi_ui/actions_view.hpp` | `ActionsView`: Skunk Works, a grid of one-press actions |
| `hmi_ui/diagnostics_view.hpp` | `DiagnosticsView`: the MIB's live readings, and marking them stale |
| `hmi_ui/hold_gesture.hpp` | `HoldGesture`, `HoldEngine`: hold an input until it fills, and something happens |
| `hmi_ui/lock_view.hpp` | `LockView`: the padlock and the ring round it |
| `hmi_ui/log_view.hpp` | `LogView`: the Log screen |
| `hmi_ui/drive_band_view.hpp` | `DriveBandView`: the Drive screen's speed and drive-profile buttons |
| `hmi_ui/joystick_view.hpp` | `JoystickView`: the Joystick screen's axis bars and button count |
| `hmi_ui/refusal_view.hpp` | `RefusalView`: the banners that say why driving or the seat is not permitted |
| `hmi_ui/estop_cause.hpp` | `EStopCause`: what the e-stop subject holds |
| `hmi_ui/bench_pin_view.hpp` | `BenchPinView`: the PIN screen in front of the bench tools. The entry is `PinModel` in `hmi_models` |
| `hmi_ui/status_band_view.hpp` | `StatusBandView`: the DRIVE and STATE cells of every screen's band |
| `hmi_ui/rtps_label_view.hpp` | `RtpsLabelView`: the top bar's RTPS label, its colour and its blink |
| `hmi_ui/topbar_view.hpp` | `TopBarView`: the top bar's clock and link text |
| `hmi_ui/battery_view.hpp` | `BatteryView`: the chair's battery in the top bar |
| `hmi_ui/brightness_view.hpp` | `BrightnessView`: the backlight level, and saving it once it stops changing |
| `hmi_ui/display_flip.hpp` | `DisplayFlip`: drawing straight into the panel, "Flip screen", and the touch input that turns with it |
| `hmi_ui/overdraw.hpp` | Clearing the background fills nobody can see, and the flag that exempts an overlay |
| `hmi_ui/widget_tree.hpp` | Walks over a widget and everything under it: focus, click focus, mirrored states |
| `hmi_ui/fps_meter.hpp` | `FpsMeter`: render time per frame, a bench switch that is off |
| `hmi_ui/shared_subjects.hpp` | `SharedSubjects`: the subjects `main` still defines and several views read |
| `hmi_ui/link_state.hpp` | `LinkState`: what the link subject holds. `main` checks it against `net_link`'s |
| `hmi_ui/colours.hpp` | Colours that are not in the SquareLine theme |
| `hmi_ui/fn.hpp` | `Fn`: a callback in a view's `Config`, a plain function or a bound method, with no allocation |

## Rules

- Everything here runs on the UI task, or in `app_main` before that task starts.
- A view gets what it needs through its `Config`. It does not reach into `main`.
- Dependencies: `lvgl`, `ui` (the SquareLine export), `hmi_models` and `hmi_format`.
- Nothing here commands motion. The seat page's requests stay in `main`.

## Tests

The models are host tested (`L1-MOD`). The views are compared with the release on the board
(`tools/bench/parity.py`, scenario `walk`) and on the PC (`tests/host/app`).
