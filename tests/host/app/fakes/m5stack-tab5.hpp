// The Tab5 board class, as main.cpp uses it.
#pragma once

#include <atomic>
#include <cmath>
#include <ctime>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "idf_fake.h"

#include "base_component.hpp"
#include "button.hpp"
#include "fast_math.hpp"
#include "i2c.hpp"
#include "lvgl.h"
#include "task.hpp"
#include "touchpad_input.hpp"

namespace espp {
class M5StackTab5 {
public:
  class Imu {
  public:
    struct Value {
      union {
        struct {
          float x, y, z;
        };
        struct {
          float roll, pitch, yaw;
        };
      };
    };
    using filter_fn = std::function<Value(float, const Value &, const Value &)>;
    explicit Imu(filter_fn filter)
        : filter_(std::move(filter)) {}
    bool update(float dt, std::error_code &ec) {
      ec.clear();
      if (dt > 0 && filter_) { // as the BMI270 driver
        orientation_ = filter_(dt, get_accelerometer(), get_gyroscope());
      }
      return true;
    }
    Value get_accelerometer() const { return Value{{{0.01f, 0.02f, 0.99f}}}; }
    Value get_gyroscope() const { return Value{{{0.1f, -0.2f, 0.05f}}}; }
    float get_temperature() const { return 31.5f; }
    Value get_orientation() const { return orientation_; }
    Value get_gravity_vector() const { return get_accelerometer(); }

  private:
    filter_fn filter_;
    Value orientation_{{{0, 0, 0}}};
  };
  struct SdCardConfig {};
  struct BatteryStatus {
    float voltage_v, current_ma, power_mw, charge_percent;
    bool is_charging, is_present;
  };
  using touch_callback_t = std::function<void(const TouchpadData &)>;
  using button_callback_t = Interrupt::event_callback_fn;

  static M5StackTab5 &get();

  I2c &internal_i2c() { return i2c_; }
  bool initialize_io_expanders() { return true; }
  std::optional<bool> get_io_expander_output(uint8_t, uint8_t) { return true; }
  bool initialize_lcd() { return true; }
  const char *get_display_controller_name() const { return "ST7123"; }
  bool initialize_display(size_t pixel_buffer_size);
  bool initialize_touch(const touch_callback_t &callback);
  bool initialize_imu(const Imu::filter_fn &filter = nullptr);
  bool initialize_sdcard(const SdCardConfig &) { return false; }
  bool get_sd_card_info(uint32_t *, uint32_t *) { return false; }
  bool initialize_rtc() { return true; }
  bool get_rtc_time(std::tm &out);
  bool set_rtc_time(const std::tm &time);
  bool initialize_battery_monitoring() { return true; }
  void set_charging_enabled(bool) {}
  BatteryStatus read_battery_status() const { return get_battery_status(); }
  BatteryStatus get_battery_status() const { return {7.9f, 120.0f, 948.0f, 71.0f, true, true}; }
  bool initialize_audio() { return true; }
  bool initialize_button(const button_callback_t &callback);
  void audio_sample_rate(uint32_t hz);
  void mute(bool on);
  void volume(float percent);
  size_t play_audio(std::span<const uint8_t> data);
  void brightness(float percent);
  float brightness() const { return brightness_; }
  static constexpr size_t display_width() { return 720; }
  static constexpr size_t display_height() { return 1280; }
  size_t rotated_display_width() const { return display_width(); }
  size_t rotated_display_height() const { return display_height(); }
  esp_lcd_panel_handle_t lcd_panel_handle() { return this; }
  bool present_frame(const uint8_t *frame);
  std::shared_ptr<Imu> imu() const { return imu_; }
  std::shared_ptr<TouchpadInput> touchpad_input() const { return touchpad_input_; }
  TouchpadData touchpad_convert(const TouchpadData &data) const { return data; }

  // the script's side
  void touch_from_script(const TouchpadData &data);
  void button_from_script(bool down);
  const uint8_t *shown() const { return shown_; }

private:
  I2c i2c_;
  std::shared_ptr<Imu> imu_;
  std::shared_ptr<TouchpadInput> touchpad_input_;
  touch_callback_t touch_callback_;
  button_callback_t button_callback_;
  std::recursive_mutex touch_mutex_;
  TouchpadData touch_data_;
  float brightness_ = 100.0f;
  const uint8_t *shown_ = nullptr;
};
} // namespace espp
