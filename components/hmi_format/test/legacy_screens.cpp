// Verbatim copies of the Internet screen's text helpers (see legacy_screens.hpp). Each body is
// the source named above it; where the original is an expression inside a label call, the copy
// returns that expression and a comment quotes the call. fmt is espp's header-only fmt 12.1
// (format.hpp, as main/ includes it).

#include "legacy_screens.hpp"

#include "format.hpp"

namespace legacy {

// main/internet_ui.cpp:123; lv_label_set_text(ui_NetSignalValue, <this>.c_str() or "--")
std::string signal_text(std::optional<int> rssi) {
  return rssi ? fmt::format("{} dBm", *rssi).c_str() : "--";
}

// main/internet_ui.cpp:277; lv_label_set_text(<the row's signal label>, fmt::format(...).c_str())
std::string net_row_signal_text(bool secured, int rssi) {
  return fmt::format("{}{} dBm", secured ? "" : "open  ", rssi);
}

} // namespace legacy
