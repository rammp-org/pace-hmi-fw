// The click sound as main.cpp had it in v6.1.0-alpha: the test's oracle. The bodies are
// verbatim; only the embedded file, the speaker and LVGL are stand-ins.
#include "legacy_sound.hpp"

#include <atomic>

#include "speaker_log.hpp"

namespace {

std::vector<uint8_t> audio_bytes;
std::atomic<bool> sounds_on{true};
std::vector<uint8_t> wav_file;
sound_test::Bench *bench = nullptr;

// Stand-ins for espp and LVGL.
namespace espp {
struct M5StackTab5 {
  static M5StackTab5 &get() {
    static M5StackTab5 tab5;
    return tab5;
  }
  void play_audio(const std::vector<uint8_t> &data) { bench->play(data); }
};
} // namespace espp
struct lv_timer_t {
  void (*cb)(lv_timer_t *);
};
uint32_t lv_tick_get() { return bench->now_ms; }
// LVGL 9's own arithmetic (lv_tick.c).
uint32_t lv_tick_elaps(uint32_t prev_tick) {
  const uint32_t act_time = lv_tick_get();
  if (act_time >= prev_tick) {
    prev_tick = act_time - prev_tick;
  } else {
    prev_tick = UINT32_MAX - prev_tick + 1;
    prev_tick += act_time;
  }
  return prev_tick;
}
lv_timer_t *lv_timer_create(void (*cb)(lv_timer_t *), uint32_t period, void * /*user_data*/) {
  static lv_timer_t timer;
  timer.cb = cb;
  bench->later(period, [cb] { cb(nullptr); });
  return &timer;
}
void lv_timer_set_repeat_count(lv_timer_t * /*timer*/, int32_t count) { bench->repeat = count; }

static bool load_audio(size_t &out_size, size_t &out_sample_rate) {
  // if the audio_bytes vector is already populated, return the size
  if (audio_bytes.size() > 0) {
    return true;
  }

  // load the audio data. these are configured in the CMakeLists.txt file

  const uint8_t *click_wav_start = wav_file.data(); // was the embedded click.wav
  const uint8_t *click_wav_end = wav_file.data() + wav_file.size();
  audio_bytes = std::vector<uint8_t>(click_wav_start, click_wav_end);
  // ensure we have at least a wav header
  if (audio_bytes.size() < 44) {
    audio_bytes.clear();
    return false;
  }
  // get the sample rate from the wav header (bytes 24-27)
  uint32_t sample_rate = *(reinterpret_cast<const uint32_t *>(&audio_bytes[24]));
  // set the audio sample rate accordingly
  // decode the wav file header (first 44 bytes) and remove it
  if (audio_bytes.size() > 44) {
    audio_bytes.erase(audio_bytes.begin(), audio_bytes.begin() + 44);
  }
  out_size = audio_bytes.size();
  out_sample_rate = sample_rate;
  return true;
}

static void click_now(espp::M5StackTab5 &tab5) {
  if (audio_bytes.size() > 0) {
    tab5.play_audio(audio_bytes);
  }
}

// The click: a touch landing, the stick button selecting, a hold completing.
// Silent with UI Settings "Sounds" off.
static void play_click(espp::M5StackTab5 &tab5) {
  if (sounds_on.load()) {
    click_now(tab5);
  }
}

// "Can't do that": the click twice, kRefusalGapMs apart. One click is a touch
// landing, so two in quick succession reads as a no. Played when a greyed
// control is pressed and when a warning or error banner comes up. A greyed
// press that also raises a banner is one refusal, not two, so a second within
// kRefusalQuietMs is dropped.
//
// The audio queue holds about one click's worth, so the second is queued by a
// one-shot timer rather than appended now. LVGL task, or under lvgl_mutex.
static constexpr uint32_t kRefusalGapMs = 110;
static constexpr uint32_t kRefusalQuietMs = 400;

//
// `warning` is a banner coming up. Sounds off silences the rest -- a greyed
// press is still felt -- but never a warning or an error.
bool played = false; // was a static local: reset() needs it
uint32_t last_ms = 0;

static void play_refusal(bool warning) {
  if (!warning && !sounds_on.load()) {
    return;
  }
  if (played && lv_tick_elaps(last_ms) < kRefusalQuietMs) {
    return;
  }
  played = true;
  last_ms = lv_tick_get();
  click_now(espp::M5StackTab5::get());
  lv_timer_t *second = lv_timer_create([](lv_timer_t *) { click_now(espp::M5StackTab5::get()); },
                                       kRefusalGapMs, nullptr);
  lv_timer_set_repeat_count(second, 1);
}

} // namespace

namespace legacy {

void reset(sound_test::Bench &b) {
  bench = &b;
  audio_bytes.clear();
  sounds_on = true;
  played = false;
  last_ms = 0;
}
bool load(const std::vector<uint8_t> &wav, size_t &size, size_t &rate) {
  wav_file = wav;
  return load_audio(size, rate);
}
void set_sounds(bool on) { sounds_on = on; }
void click() { play_click(espp::M5StackTab5::get()); }
void refusal(bool warning) { play_refusal(warning); }

} // namespace legacy
