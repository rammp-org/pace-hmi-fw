# net_link

The network link and the HMI's one RTPS participant: Ethernet (W5500 over SPI) or Wi-Fi (the
Tab5's ESP32-C6 over SDIO), one at a time as Internet Settings chose; DHCP, the gateway ping,
every publisher and subscriber, and the link state. The files moved here from `main/` unchanged
and keep their function names, so callers only gained the component dependency.

**Safety-relevant** (CS-SAF-01): the stick, the drive, seat and motor-jog commands and the e-stop
leave through it, and it holds them back while the e-stop is engaged.

| Header | What |
| --- | --- |
| `rtps_comms.hpp` | Start; the link (state, Wi-Fi scan and join); the handlers, registered before start; the publishers; statistics; `rtps_comms_log_link_change` |
| `hmi_estop.hpp` | `hmi_estop`, the HMI's node of the robot-wide e-stop, and the switch input for the two Settings rows. `app_main` starts it before RTPS |
| `hmi_service_link.hpp` | The firmware-update port, refused while the chair is driven; confirms a new image after 20 s with RTPS up |

## Tasks

- `rtps_start` (one-shot: link, IP address, gateway ping, participant) and `rtps_pub` (the 2 s
  heartbeat; rebinds RTPS when the address changes), both from `rtps_comms_start`.
- espp's RTPS tasks. The handlers run on them, not on the LVGL task.

## Tests

No host test: it is board code. The message formats are in `tests/host/rtps_spec`; the link, the
commands and the e-stop are checked on the bench (`tools/bench/parity.py`, the self test's `net.*`
and `rtps.*` checks).
