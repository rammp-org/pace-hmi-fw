# hmi_rtps_spec

What only this HMI adds to the shared RTPS spec (`external/rammp-rtps`, `messages/*.hpp`), in the
shared spec's namespace `rammp`. One header, `include/hmi_rtps_spec.hpp`: constants and pure
functions, no state. It moved here from `main/` unchanged.

| Part | What |
| --- | --- |
| `to_string(MibSystemState)`, `to_string(DriveProfile)`, `index_of(SeatAxis)` | names for labels, banners and logs ("?" for a value this firmware does not know) |
| `seat_field`, `scale_of`, `seat_raw`, `seat_units` | a seat axis' MIB field, and the conversion between wire units and the screens' raw integers |
| `kMibStatusPeriod`, `kMibStatusTimeout`, `kDiagPeriod`, `kDiagTimeout` | what this HMI expects of the MIB |
| `kEStopPolicy`, `kEStopSelf`, `kEStopClearer`, `kEStopNeedsMib` | the e-stop's timing and names |
| `kMcbTextLen`, `kErrorTextLen`, `kErrorFooterLen`, `kMphPerMps`, `kSpeedMaxTenths` | display limits |
| `UInt32`, `SelfTestReport`, `SelfTest*`, `kHmi*` topics, `tag_of`, `tagged` | the bench PC's topics (a production MIB ignores them) |
| `kHmi*Title`, `kHmi*Text`, `kHmi*Footer`, `kHmi*Fmt` | the warnings the HMI raises itself, sized for the banner they share with the MIB's |

`scripts/rammp_rtps.py` parses this header and the shared ones for the PC tools.

**Safety-relevant in part** (CS-SAF-01): `seat_units` scales the target of every SeatCommand, and
the e-stop policy decides when silence counts as a press.

**Precondition:** `seat_raw` needs a finite value that fits an `int32_t`; NaN or a huge value is
undefined behaviour. The release calls it with what the MIB sent, unchecked (hazard H8).

## Tests

`tests/host/rtps_spec` (L1-RTPS, RTPS-001..065): every helper, name and number here, every message
through espp's codec, damaged input, and the same bytes from the host codec.

## Tasks

None.
