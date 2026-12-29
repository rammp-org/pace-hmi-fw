#pragma once

// The stick's three pots, read fresh each time they are asked for.

#include <optional>

#include "oneshot_adc.hpp"
#include "stick/stick_pipeline.hpp"

// X/Y: ADC1_CH0/CH1 = GPIO16/GPIO17 on the M5-Bus header.
// Twist: ADC2_CH3 = GPIO52 on the M5-Bus (the W5500 INT moved to GPIO4 to
// free it — analog inputs can't be re-routed through the GPIO matrix).
// Every axis is read oneshot, by the stick task itself, each cycle (issue #40).
// X/Y used to come from espp's ContinuousAdc: a background task at priority 5
// fills a cache that get_mv() returns with no age check, so a starved or
// stalled task left the stick publishing its last value (centred) for good.
// A oneshot read is fresh or fails; a failed read publishes nothing, and the
// MIB stops the chair on a silent stick.
class StickAdc {
public:
  // One cycle's reads, in raw mV. An axis is empty if every read of it failed.
  hmi::stick::RawReadsMv read();

private:
  static constexpr espp::AdcConfig VERTICAL{
      .unit = ADC_UNIT_1, .channel = ADC_CHANNEL_0, .attenuation = ADC_ATTEN_DB_12};
  static constexpr espp::AdcConfig HORIZONTAL{
      .unit = ADC_UNIT_1, .channel = ADC_CHANNEL_1, .attenuation = ADC_ATTEN_DB_12};
  static constexpr espp::AdcConfig TWIST{
      .unit = ADC_UNIT_2, .channel = ADC_CHANNEL_3, .attenuation = ADC_ATTEN_DB_12};

  espp::OneshotAdc xy_adc_{{.unit = ADC_UNIT_1, .channels = {VERTICAL, HORIZONTAL}}};
  espp::OneshotAdc twist_adc_{{.unit = ADC_UNIT_2, .channels = {TWIST}}};
};
