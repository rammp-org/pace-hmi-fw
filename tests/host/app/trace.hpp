// What a run did, one line per event: "<ms> <kind> <text>". Two builds behave the same when
// their traces are the same.
#pragma once

#include <string_view>

#include "fmt/format.h"

namespace trace {
void open(const char *path);
void line(std::string_view kind, std::string_view text);
template <class... Args>
void event(std::string_view kind, fmt::format_string<Args...> f, Args &&...args) {
  line(kind, fmt::format(f, std::forward<Args>(args)...));
}
[[noreturn]] void finish(); // the end of the run
} // namespace trace
