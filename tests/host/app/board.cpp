#include "board.hpp"

#include <algorithm>
#include <unistd.h>

#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>

#include "button.hpp"
#include "log_capture.hpp"
#include "m5stack-tab5.hpp"
#include "oneshot_adc.hpp"
#include "remote_ui.hpp"
#include "storage.hpp"

#include "sched.hpp"
#include "trace.hpp"

// ---- trace -------------------------------------------------------------------------------
namespace {
FILE *trace_file = nullptr;
}
void trace::open(const char *path) { trace_file = std::fopen(path, "w"); }
void trace::line(std::string_view kind, std::string_view text) {
  if (trace_file != nullptr) {
    const int64_t us = sched::now_us();
    std::fprintf(trace_file, "%lld.%03lld %.*s %.*s\n", static_cast<long long>(us / 1000),
                 static_cast<long long>(us % 1000), static_cast<int>(kind.size()), kind.data(),
                 static_cast<int>(text.size()), text.data());
  }
}
#if APP_COVERAGE
extern "C" void __gcov_dump(void);
#endif
void trace::finish() {
  if (trace_file != nullptr) {
    std::fclose(trace_file);
  }
#if APP_COVERAGE
  __gcov_dump();
#endif
  _exit(0); // the firmware's tasks never end
}

// ---- inputs ------------------------------------------------------------------------------
namespace {
struct ButtonPin {
  espp::Interrupt::PinConfig config{};
  int last = 1;
  bool pressed = false;
} button_pin;

// The side button's interrupt queue and task, as espp::Interrupt has them.
void button_poll() {
  const int now = board::gpio(button_pin.config.gpio_num);
  if (now != button_pin.last) {
    button_pin.last = now;
    const bool active = now == static_cast<int>(button_pin.config.active_level);
    button_pin.config.callback({static_cast<uint8_t>(button_pin.config.gpio_num), active});
  }
}
RemoteUiConfig remote;
} // namespace

board::Stick &board::stick() {
  static Stick s;
  return s;
}
void board::touch(int x, int y) {
  espp::M5StackTab5::get().touch_from_script(
      {.num_touch_points = 1, .x = static_cast<uint16_t>(x), .y = static_cast<uint16_t>(y)});
}
void board::touch_release() { espp::M5StackTab5::get().touch_from_script({}); }
void board::press_side_button(bool down) {
  if (button_pin.config.callback) {
    set_gpio(button_pin.config.gpio_num, down ? 0 : 1);
    button_poll();
  }
}
const char *board::screen_name() {
  if (!remote.screen_name) {
    return "?";
  }
  std::lock_guard<std::recursive_mutex> lock(*remote.lvgl_mutex);
  return remote.screen_name();
}

espp::Button::Button(const Config &config) { button_pin.config = config.interrupt_config; }

std::optional<int> espp::OneshotAdc::read_mv(const AdcConfig &config) {
  const board::Stick &s = board::stick();
  if (s.read_fails) {
    return std::nullopt;
  }
  static uint32_t n = 0;
  const int ripple = static_cast<int>(++n * 2654435761u >> 30) - 1; // -1..2 mV
  const float mv = config.unit == ADC_UNIT_2         ? s.twist
                   : config.channel == ADC_CHANNEL_0 ? s.vertical
                                                     : s.horizontal;
  return static_cast<int>(mv) + ripple;
}

#if APP_HAS_STICK_INJECT
std::optional<StickMv> remote_ui_stick() { return std::nullopt; }
#endif
void remote_ui_start(const RemoteUiConfig &config) { remote = config; }

// ---- I2C: the DRV2605 answers; GO clears by itself ----------------------------------------
bool espp::I2c::probe_device(uint8_t address) { return address == 0x5A || address == 0x68; }
bool espp::I2c::read_at_register(uint8_t address, uint8_t reg, uint8_t *data, size_t size) {
  return i2c_read_register(address, reg, data, size);
}
bool espp::i2c_write(uint8_t address, const uint8_t *data, size_t size) {
  std::string bytes;
  for (size_t i = 0; i < size; ++i) {
    bytes += fmt::format(" {:02x}", data[i]);
  }
  trace::event("I2C", "{:02x}:{}", address, bytes);
  return address == 0x5A;
}
bool espp::i2c_read_register(uint8_t address, uint8_t reg, uint8_t *data, size_t size) {
  std::memset(data, 0, size);
  if (address == 0x5A && reg == 0 && size > 0) {
    data[0] = 0xE0;
  }
  return address == 0x5A;
}

// ---- the board class ---------------------------------------------------------------------
namespace espp {
M5StackTab5 &M5StackTab5::get() {
  static auto *tab5 = new M5StackTab5; // outlives every task
  return *tab5;
}
bool M5StackTab5::initialize_display(size_t) {
  lv_init();
  lv_tick_set_cb(xTaskGetTickCount);
  lv_delay_set_cb([](uint32_t ms) { vTaskDelay(ms); });
  lv_display_t *display = lv_display_create(board::WIDTH, board::HEIGHT);
  static std::array<uint8_t, board::WIDTH * 40 * 2> first;
  lv_display_set_buffers(display, first.data(), nullptr, first.size(),
                         LV_DISPLAY_RENDER_MODE_PARTIAL);
  lv_display_set_flush_cb(
      display, [](lv_display_t *d, const lv_area_t *, uint8_t *) { lv_display_flush_ready(d); });
  lv_display_set_default(display);
  return true;
}
bool M5StackTab5::initialize_touch(const touch_callback_t &callback) {
  touch_callback_ = callback;
  touchpad_input_ = std::make_shared<TouchpadInput>(
      TouchpadInput::Config{.touchpad_read =
                                [this](uint8_t *n, uint16_t *x, uint16_t *y, uint8_t *state) {
                                  std::lock_guard<std::recursive_mutex> lock(touch_mutex_);
                                  *n = touch_data_.num_touch_points;
                                  *x = touch_data_.x;
                                  *y = touch_data_.y;
                                  *state = touch_data_.btn_state;
                                },
                            .log_level = Logger::Verbosity::WARN});
  return true;
}
void M5StackTab5::touch_from_script(const TouchpadData &data) {
  {
    std::lock_guard<std::recursive_mutex> lock(touch_mutex_);
    touch_data_ = data;
  }
  if (touch_callback_) {
    touch_callback_(data);
  }
}
bool M5StackTab5::initialize_imu(const Imu::filter_fn &filter) {
  imu_ = std::make_shared<Imu>(filter);
  return true;
}
bool M5StackTab5::get_rtc_time(std::tm &out) {
  const time_t t = 1767268800 + sched::now_us() / 1'000'000; // 2026-01-01 12:00
  gmtime_r(&t, &out);
  return true;
}
bool M5StackTab5::set_rtc_time(const std::tm &time) {
  trace::event("RTC", "{:%Y-%m-%d %H:%M:%S}", time);
  return true;
}
bool M5StackTab5::initialize_button(const button_callback_t &callback) {
  button_callback_ = callback;
  return true;
}
void M5StackTab5::button_from_script(bool down) {
  button_callback_({.gpio_num = 35, .active = down});
}
void M5StackTab5::audio_sample_rate(uint32_t hz) { trace::event("AUDIO", "rate {}", hz); }
void M5StackTab5::mute(bool on) { trace::event("AUDIO", "mute {}", on); }
void M5StackTab5::volume(float percent) { trace::event("AUDIO", "volume {}", percent); }
size_t M5StackTab5::play_audio(std::span<const uint8_t> data) {
  trace::event("AUDIO", "play {} bytes", data.size());
  return data.size();
}
void M5StackTab5::brightness(float percent) {
  brightness_ = percent;
  trace::event("BACKLIGHT", "{}", percent);
}
bool M5StackTab5::present_frame(const uint8_t *frame) {
  shown_ = frame;
  static uint64_t last = 0;
  if (const uint64_t hash = board::frame_hash(); hash != last) {
    last = hash;
    trace::event("FRAME", "{:016x}", hash);
  }
  sched::sleep_us(16'667 - sched::now_us() % 16'667); // the next vsync
  lv_display_flush_ready(lv_display_get_default());
  return true;
}
} // namespace espp

uint64_t board::frame_hash() {
  const uint8_t *frame = espp::M5StackTab5::get().shown();
  if (frame == nullptr) {
    return 0;
  }
  uint64_t h = 0x9E3779B97F4A7C15u;
  for (size_t i = 0; i < size_t{WIDTH} * HEIGHT * 2; i += 8) {
    uint64_t w = 0;
    std::memcpy(&w, frame + i, 8);
    h = (h ^ w) * 0xFF51AFD7ED558CCDu;
    h ^= h >> 32;
  }
  return h;
}
bool board::save_frame(const std::string &path) {
  const uint8_t *frame = espp::M5StackTab5::get().shown();
  std::ofstream out(path, std::ios::binary);
  if (frame == nullptr || !out) {
    return false;
  }
  out << "P6\n" << WIDTH << ' ' << HEIGHT << "\n255\n";
  std::string rgb;
  rgb.reserve(size_t{WIDTH} * HEIGHT * 3);
  for (size_t i = 0; i < size_t{WIDTH} * HEIGHT; ++i) {
    const unsigned v = frame[2 * i] | frame[2 * i + 1] << 8;
    rgb += static_cast<char>((v >> 11) << 3);
    rgb += static_cast<char>((v >> 5 & 63) << 2);
    rgb += static_cast<char>((v & 31) << 3);
  }
  out << rgb;
  return out.good();
}

// ---- files: a folder on the PC -----------------------------------------------------------
std::string board::storage_dir() {
  const char *dir = std::getenv("APP_STORAGE");
  return dir != nullptr ? dir : "/tmp/hmi-app-storage";
}
std::string storage_path(std::string_view name) {
  return board::storage_dir() + "/" + std::string(name);
}
bool storage_write(std::string_view name, std::string_view contents) {
  std::string flat(contents);
  std::replace(flat.begin(), flat.end(), '\n', '|');
  trace::event("FILE", "{} {}", name, flat);
  std::ofstream out(storage_path(name), std::ios::binary);
  out << contents;
  return out.good();
}
void storage_migrate_legacy() {}

// ---- the log: a line at a time into the trace and the LogScreen's ring --------------------
namespace {
struct LogLine {
  LogLevel level;
  std::string text;
};
std::vector<LogLine> &log_lines() {
  static auto *lines = new std::vector<LogLine>;
  return *lines;
}
std::mutex log_mutex;

void log_commit(const std::string &raw) {
  LogLine line{LogLevel::Plain, {}};
  for (size_t i = 0; i < raw.size(); ++i) {
    if (raw[i] == '\x1b') {
      const size_t end = raw.find('m', i);
      const std::string code = raw.substr(i, end - i);
      line.level = code.find("31") != std::string::npos   ? LogLevel::Error
                   : code.find("33") != std::string::npos ? LogLevel::Warning
                                                          : line.level;
      i = end == std::string::npos ? raw.size() : end;
    } else if (static_cast<unsigned char>(raw[i]) >= 0xC0) {
      line.text += '-';
    } else if (raw[i] >= 0x20 && static_cast<unsigned char>(raw[i]) < 0x7F) {
      line.text += raw[i];
    }
  }
  if (line.text.size() > kLogCaptureLineLen) {
    line.text = line.text.substr(0, kLogCaptureLineLen - 3) + "...";
  }
  trace::line("LOG", line.text);
  std::lock_guard<std::mutex> lock(log_mutex);
  log_lines().push_back(std::move(line));
}

ssize_t log_write(void *, const char *data, size_t size) {
  static std::string partial;
  for (size_t i = 0; i < size; ++i) {
    if (data[i] == '\n') {
      std::string line;
      line.swap(partial);
      log_commit(std::move(line));
    } else {
      partial += data[i];
    }
  }
  return static_cast<ssize_t>(size);
}
bool log_on = false;
} // namespace

void log_capture_start() {
  FILE *stream = fopencookie(
      nullptr, "w", {.read = nullptr, .write = log_write, .seek = nullptr, .close = nullptr});
  std::setvbuf(stream, nullptr, _IOLBF, 1024);
  stdout = stream;
  log_on = true;
}
bool log_capture_active() { return log_on; }
uint32_t log_capture_count() {
  std::lock_guard<std::mutex> lock(log_mutex);
  return static_cast<uint32_t>(log_lines().size());
}
uint32_t log_capture_visit(const std::function<void(LogLevel, std::string_view)> &visit) {
  std::lock_guard<std::mutex> lock(log_mutex);
  const size_t n = log_lines().size();
  for (size_t i = n > kLogCaptureLines ? n - kLogCaptureLines : 0; i < n; ++i) {
    visit(log_lines()[i].level, log_lines()[i].text);
  }
  return static_cast<uint32_t>(n);
}
