// The stick's ADC: board::stick() with the ripple a real one has.
#pragma once

#include <optional>
#include <vector>

enum adc_unit_t { ADC_UNIT_1, ADC_UNIT_2 };
enum adc_channel_t { ADC_CHANNEL_0, ADC_CHANNEL_1, ADC_CHANNEL_2, ADC_CHANNEL_3 };
enum adc_atten_t { ADC_ATTEN_DB_12 };

namespace espp {
struct AdcConfig {
  adc_unit_t unit;
  adc_channel_t channel;
  adc_atten_t attenuation;
};
class OneshotAdc {
public:
  struct Config {
    adc_unit_t unit;
    std::vector<AdcConfig> channels;
  };
  explicit OneshotAdc(const Config &) {}
  std::optional<int> read_mv(const AdcConfig &config);
};
} // namespace espp
