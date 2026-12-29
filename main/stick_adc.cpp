#include "stick_adc.hpp"

namespace {
// Twist is the noisy axis (~50 mV peak-to-peak at rest, where X/Y read ~1
// mV): each cycle averages this many oneshot reads of it, which costs no
// lag, and the stick task lowpasses the result to iron out what is left.
constexpr int TWIST_OVERSAMPLE = 8;
// X/Y averaged over 4 oneshot reads move ~10 mV peak to peak at rest (16 mV
// worst, bench 2026-12-04), well inside the centre deadzone (~150 mV), and
// add no lag. The 16 reads of a cycle take ~4 ms (p95 6 ms) of its 33 ms.
constexpr int XY_OVERSAMPLE = 4;

// The mean of `count` fresh reads of one channel; empty if every read failed.
std::optional<float> read_mean_mv(espp::OneshotAdc &reader, const espp::AdcConfig &channel,
                                  int count) {
  float sum = 0.0f;
  int reads = 0;
  for (int i = 0; i < count; ++i) {
    if (auto mv = reader.read_mv(channel)) {
      sum += static_cast<float>(*mv);
      ++reads;
    }
  }
  if (reads == 0) {
    return {};
  }
  return sum / static_cast<float>(reads);
}
} // namespace

hmi::stick::RawReadsMv StickAdc::read() {
  // see AXIS WIRING at hmi::stick::CalibrationMv: CH1 is horizontal, CH0 is
  // vertical. In this order, as each read takes time.
  const auto vertical = read_mean_mv(xy_adc_, VERTICAL, XY_OVERSAMPLE);     // ADC1_CH0 (GPIO16)
  const auto horizontal = read_mean_mv(xy_adc_, HORIZONTAL, XY_OVERSAMPLE); // ADC1_CH1 (GPIO17)
  const auto twist = read_mean_mv(twist_adc_, TWIST, TWIST_OVERSAMPLE);     // ADC2_CH3 (GPIO52)
  return {.horizontal_mv = horizontal, .vertical_mv = vertical, .twist_mv = twist};
}
