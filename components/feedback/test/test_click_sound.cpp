// L1 cases for the click sound. FBK-001..009 say what it does; FBK-010 runs the same long,
// seeded sequences through the component and through the release's own code (legacy_sound.cpp)
// and compares every start of the speaker.

#include <atomic>
#include <cstdint>
#include <random>
#include <vector>

#include "feedback/click_sound.hpp"
#include "legacy_sound.hpp"
#include "speaker_log.hpp"
#include "test_case.hpp"

namespace {

using hmi::feedback::ClickSound;
using sound_test::Bench;

// A WAV file: a 44-byte header with `rate` in bytes 24-27, then `samples` bytes 1, 2, 3...
std::vector<uint8_t> wav(uint32_t rate, size_t samples) {
  std::vector<uint8_t> file(44, 0);
  for (size_t i = 0; i < 4; i++) {
    file[24 + i] = static_cast<uint8_t>(rate >> (8 * i));
  }
  for (size_t i = 1; i <= samples; i++) {
    file.push_back(static_cast<uint8_t>(i));
  }
  return file;
}

struct Rig {
  Bench bench;
  std::atomic<bool> sounds_on{true};
  ClickSound sound{{
      .sounds_on = sounds_on,
      .play = [this](std::span<const uint8_t> samples) { bench.play(samples); },
      .now_ms = [this] { return bench.now_ms; },
      .click_later =
          [this](uint32_t delay_ms) { bench.later(delay_ms, [this] { sound.click(); }); },
  }};
  size_t size = 0;
  size_t rate = 0;

  bool load(const std::vector<uint8_t> &file) { return sound.load(file, size, rate); }
};

const std::vector<uint8_t> kSamples{1, 2, 3};

} // namespace

TEST_CASE("FBK-001 load drops the header and reports the size and the sample rate",
          "[feedback][sound]") {
  Rig rig;
  TEST_ASSERT_TRUE(rig.load(wav(48000, 3)));
  TEST_ASSERT_EQUAL_UINT(3, rig.size);
  TEST_ASSERT_EQUAL_UINT(48000, rig.rate);
  rig.sound.play_click();
  TEST_ASSERT_EQUAL_UINT(1, rig.bench.played.size());
  TEST_ASSERT_TRUE(rig.bench.played[0].samples == kSamples);
}

TEST_CASE("FBK-002 a file shorter than a header is refused and nothing plays",
          "[feedback][sound]") {
  Rig rig;
  TEST_ASSERT_FALSE(rig.load(std::vector<uint8_t>(43, 7)));
  rig.sound.play_click();
  rig.sound.play_refusal(true);
  rig.bench.advance(200);
  TEST_ASSERT_EQUAL_UINT(0, rig.bench.played.size());
}

TEST_CASE("FBK-003 a header with no samples is kept whole, as in the release",
          "[feedback][sound]") {
  Rig rig;
  TEST_ASSERT_TRUE(rig.load(wav(16000, 0)));
  TEST_ASSERT_EQUAL_UINT(44, rig.size);
}

TEST_CASE("FBK-004 a second load changes nothing", "[feedback][sound]") {
  Rig rig;
  TEST_ASSERT_TRUE(rig.load(wav(48000, 3)));
  size_t size = 99;
  size_t rate = 98;
  TEST_ASSERT_TRUE(rig.sound.load(wav(16000, 9), size, rate));
  TEST_ASSERT_EQUAL_UINT(99, size);
  TEST_ASSERT_EQUAL_UINT(98, rate);
  rig.sound.play_click();
  TEST_ASSERT_TRUE(rig.bench.played[0].samples == kSamples);
}

TEST_CASE("FBK-005 Sounds off silences the click and the refusal", "[feedback][sound]") {
  Rig rig;
  TEST_ASSERT_TRUE(rig.load(wav(48000, 3)));
  rig.sounds_on = false;
  rig.sound.play_click();
  rig.sound.play_refusal();
  rig.bench.advance(200);
  TEST_ASSERT_EQUAL_UINT(0, rig.bench.played.size());
}

TEST_CASE("FBK-006 a warning sounds even with Sounds off, both clicks", "[feedback][sound]") {
  Rig rig;
  TEST_ASSERT_TRUE(rig.load(wav(48000, 3)));
  rig.sounds_on = false;
  rig.sound.play_refusal(true);
  rig.bench.advance(200);
  TEST_ASSERT_EQUAL_UINT(2, rig.bench.played.size());
}

TEST_CASE("FBK-007 a refusal is two clicks, 110 ms apart", "[feedback][sound]") {
  Rig rig;
  TEST_ASSERT_TRUE(rig.load(wav(48000, 3)));
  rig.bench.now_ms = 1000;
  rig.sound.play_refusal();
  rig.bench.advance(500);
  TEST_ASSERT_EQUAL_UINT(2, rig.bench.played.size());
  TEST_ASSERT_EQUAL_UINT32(1000, rig.bench.played[0].at_ms);
  TEST_ASSERT_EQUAL_UINT32(1110, rig.bench.played[1].at_ms);
}

TEST_CASE("FBK-008 a second refusal within 400 ms is dropped, at 400 ms it sounds",
          "[feedback][sound]") {
  Rig rig;
  TEST_ASSERT_TRUE(rig.load(wav(48000, 3)));
  rig.sound.play_refusal();
  rig.bench.advance(399);
  rig.sound.play_refusal(true);
  TEST_ASSERT_EQUAL_UINT(2, rig.bench.played.size());
  rig.bench.advance(1);
  rig.sound.play_refusal();
  TEST_ASSERT_EQUAL_UINT(3, rig.bench.played.size());
}

TEST_CASE("FBK-009 the quiet time holds when the clock wraps", "[feedback][sound]") {
  Rig rig;
  TEST_ASSERT_TRUE(rig.load(wav(48000, 3)));
  rig.bench.now_ms = UINT32_MAX - 100;
  rig.sound.play_refusal();
  rig.bench.advance(300);
  rig.sound.play_refusal();
  TEST_ASSERT_EQUAL_UINT(2, rig.bench.played.size());
  rig.bench.advance(100);
  rig.sound.play_refusal();
  TEST_ASSERT_EQUAL_UINT(3, rig.bench.played.size());
}

TEST_CASE("FBK-010 the same starts of the speaker as the release, over seeded sequences",
          "[feedback][sound]") {
  for (uint32_t seed = 1; seed <= 200; seed++) {
    std::minstd_rand rng(seed);
    Rig rig;
    Bench old;
    legacy::reset(old);
    rig.bench.now_ms = old.now_ms = (seed % 2 == 0) ? UINT32_MAX - 2000 : 5;
    size_t played = 0;
    for (int step = 0; step < 300; step++) {
      switch (rng() % 8) {
      case 0: {
        const bool on = rng() % 2 == 0;
        rig.sounds_on = on;
        legacy::set_sounds(on);
        break;
      }
      case 1: {
        const std::vector<uint8_t> file =
            rng() % 2 == 0 ? std::vector<uint8_t>(rng() % 44, 1)
                           : wav(static_cast<uint32_t>(8000 + rng() % 40000), rng() % 5);
        size_t size = 0;
        size_t rate = 0;
        rig.size = rig.rate = 0;
        TEST_ASSERT_EQUAL(legacy::load(file, size, rate), rig.load(file));
        TEST_ASSERT_EQUAL_UINT(size, rig.size);
        TEST_ASSERT_EQUAL_UINT(rate, rig.rate);
        break;
      }
      case 2:
        rig.sound.play_click();
        legacy::click();
        break;
      case 3:
      case 4: {
        const bool warning = rng() % 2 == 0;
        rig.sound.play_refusal(warning);
        legacy::refusal(warning);
        break;
      }
      default: {
        const auto ms = static_cast<uint32_t>(rng() % 250);
        rig.bench.advance(ms);
        old.advance(ms);
        break;
      }
      }
    }
    TEST_ASSERT_TRUE(old.played == rig.bench.played);
    played += old.played.size();
    TEST_ASSERT_GREATER_THAN_UINT(0, played);
  }
}
