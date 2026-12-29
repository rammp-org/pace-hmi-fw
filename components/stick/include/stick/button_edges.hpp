#pragma once
// hmi::stick::ButtonEdges: what one edge of the stick button (GPIO48) means. Pure logic: the
// caller passes the edge and the time.

#include <cstdint>

namespace hmi::stick {

/// A press shorter than this selects on its release (the keypad's ENTER). It equals a hold's
/// grace period, so a press short enough to select never starts a hold filling, and one long
/// enough to fill never selects (main static_asserts that the two are equal).
inline constexpr int64_t SELECT_MAX_US = 500 * 1000;
/// The press counter's debounce. espp's GPIO glitch filters are ns-scale and do nothing against
/// millisecond-scale mechanical bounce.
inline constexpr int64_t COUNT_DEBOUNCE_US = 30000;

/// The edges of one button. One instance; every call under lvgl_mutex.
class ButtonEdges {
public:
  /// What one edge asks the caller to do.
  struct Effect {
    bool select; ///< a release that ends a short press: latch the select key
    bool count;  ///< a press that counts: add one to the press counter
  };

  /// @brief The button went down.
  /// @param now_us the time
  /// @param ends_mode the MIB is in a mode this press ends: the press is spent on that, so it
  ///        neither selects nor counts as a hold until it is let go, even once the MIB is back
  ///        in IDLE
  [[nodiscard]] constexpr Effect press(int64_t now_us, bool ends_mode) noexcept {
    pressed_at_us_ = now_us;
    spent_ = ends_mode;
    const bool count = (now_us - last_counted_us_) > COUNT_DEBOUNCE_US;
    if (count) {
      last_counted_us_ = now_us;
    }
    return {.select = false, .count = count};
  }

  /// @brief The button came up. Bounce included: every edge gets here.
  /// @param now_us the time
  [[nodiscard]] constexpr Effect release(int64_t now_us) const noexcept {
    return {.select = !spent_ && now_us - pressed_at_us_ < SELECT_MAX_US, .count = false};
  }

  /// Whether the last press began in a mode it ends.
  [[nodiscard]] constexpr bool spent() const noexcept { return spent_; }

private:
  int64_t pressed_at_us_ = 0;
  int64_t last_counted_us_ = 0;
  bool spent_ = false;
};

} // namespace hmi::stick
