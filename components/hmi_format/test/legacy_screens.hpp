#pragma once
// Characterisation oracle for the Internet screen's text helpers: verbatim copies of them as
// main/internet_ui.cpp has them at v6.1.0-alpha, before they move to components/hmi_format.
// legacy_screens.cpp formats with fmt (espp's format.hpp, the one the firmware links), so
// goldens_screens.hpp records what the firmware drew. Test only: nothing in the firmware links it.

#include <optional>
#include <string>

namespace legacy {

// main/internet_ui.cpp:123 (main_refresh: the signal value)
std::string signal_text(std::optional<int> rssi);
// main/internet_ui.cpp:277 (networks_fill: a network row's signal text)
std::string net_row_signal_text(bool secured, int rssi);

} // namespace legacy
