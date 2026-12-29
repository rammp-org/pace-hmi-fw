#pragma once
// The bench both sides of the comparison play on: a speaker that records what it was given and
// when, a clock, and one-shot timers. Test-only.

#include <cstdint>
#include <functional>
#include <span>
#include <utility>
#include <vector>

namespace sound_test {

/// One start of the speaker.
struct Played {
  uint32_t at_ms;
  std::vector<uint8_t> samples;
  bool operator==(const Played &) const = default;
};

struct Bench {
  uint32_t now_ms = 0;
  int32_t repeat = 0; ///< the last lv_timer_set_repeat_count (legacy only)
  std::vector<Played> played;

  void play(std::span<const uint8_t> data) {
    played.push_back({now_ms, std::vector<uint8_t>(data.begin(), data.end())});
  }
  void later(uint32_t delay_ms, std::function<void()> fn) {
    timers_.push_back({delay_ms, std::move(fn)});
  }
  /// Moves the clock on, a millisecond at a time, and runs the timers that fall due.
  void advance(uint32_t ms) {
    for (; ms > 0; ms--) {
      now_ms++;
      std::vector<std::function<void()>> due;
      for (auto it = timers_.begin(); it != timers_.end();) {
        if (--it->left_ms == 0) {
          due.push_back(std::move(it->fn));
          it = timers_.erase(it);
        } else {
          ++it;
        }
      }
      for (const auto &fn : due) {
        fn();
      }
    }
  }

private:
  struct Timer {
    uint32_t left_ms;
    std::function<void()> fn;
  };
  std::vector<Timer> timers_;
};

} // namespace sound_test
