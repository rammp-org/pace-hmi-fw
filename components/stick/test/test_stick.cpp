// L1 tests of components/stick.
//
// STK-001..004  the release's code (legacy_stick.cpp, verbatim) and hmi::stick side by side:
//               the same inputs, and everything that comes out equal, bit for bit
// STK-010..021  what must hold on the way to the chair, each stated on its own
// STK-030..034  the pure stages
// STK-040..043  the button's edges

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <optional>
#include <random>

#include "legacy_stick.hpp"
#include "stick/button_edges.hpp"
#include "stick/stick_pipeline.hpp"
#include "test_case.hpp"

void stick_test::World::note(char kind, float a, float b, float c, int buttons) {
  events.push_back(
      {kind,
       {std::bit_cast<uint32_t>(a), std::bit_cast<uint32_t>(b), std::bit_cast<uint32_t>(c)},
       buttons});
}

namespace {

using hmi::stick::ButtonEdges;
using hmi::stick::CalibrationMv;
using hmi::stick::Position;
using hmi::stick::RawReadsMv;
using hmi::stick::SeatTarget;
using hmi::stick::StickPipeline;
using stick_test::Event;
using stick_test::Inputs;
using stick_test::KEYS;
using stick_test::START_CAL;
using stick_test::World;

/// The rest of the firmware, as main joins the pipeline to it.
struct Io {
  World &w;
  std::optional<CalibrationMv> take_new_calibration() { return w.take_new_calibration(); }
  float smooth_twist_mv(float mv) { return w.smooth(mv); }
  void note_raw_mv(float h, float v, float t) { w.note('r', h, v, t); }
  bool calibrating() const { return w.in.calibrating; }
  bool swap() const { return w.in.swap; }
  bool invert_x() const { return w.in.invert_x; }
  bool invert_y() const { return w.in.invert_y; }
  int sensitivity() const { return w.in.sensitivity; }
  bool ends_mode() const { return w.in.takes_over || w.in.push_assist; }
  bool push_assist() const { return w.in.push_assist; }
  bool start_is_button() const { return w.in.start_is_button; }
  void refuse_push() { w.refused_push = true; }
  uint32_t key() const { return w.key; }
  uint32_t remote_key() const { return w.in.remote_key; }
  void set_key(uint32_t key) { w.key = key; }
  void set_flick(uint32_t key) { w.flick = key; }
  void show(const Position &p) {
    w.bars = {static_cast<int32_t>(p.x * 100.0f), static_cast<int32_t>(p.y * 100.0f),
              static_cast<int32_t>(p.twist * 100.0f)};
  }
  void centred() { w.wait_centre = false; }
  bool button_pressed() const { return w.button; }
  void exit_push_assist() { w.note('e'); }
  bool takes_over() const { return w.in.takes_over; }
  bool drives() const { return w.in.drives; }
  bool wait_centre() const { return w.wait_centre; }
  bool publish(const Position &p, bool pressed) {
    w.note('p', p.x, p.y, p.twist, pressed ? 1 : 0);
    return w.in.publishes;
  }
  SeatTarget seat_target() const { return static_cast<SeatTarget>(w.in.seat); }
  void publish_seat(SeatTarget target, const Position &p, bool pressed) {
    w.note(target == SeatTarget::SEAT ? 's' : 'w', p.x, p.y, p.twist, pressed ? 1 : 0);
  }
};

bool new_cycle(StickPipeline &pipeline, World &w, const RawReadsMv &raw) {
  w.refused_push = false;
  Io io{w};
  return pipeline.cycle(io, raw);
}

void new_edge(ButtonEdges &edges, World &w, bool active) {
  w.button = active;
  w.select = false;
  w.refused_push = false;
  const bool ends_mode = w.in.takes_over || w.in.push_assist;
  const auto effect = active ? edges.press(w.now_us, ends_mode) : edges.release(w.now_us);
  w.refused_push = active && w.in.push_assist && !w.in.start_is_button;
  w.select = effect.select;
  w.count += effect.count ? 1 : 0;
  w.spent = edges.spent();
}

/// Both sides, kept for the whole program: the release's code has its state in statics.
struct Pair {
  World old_w;
  World new_w;
  StickPipeline pipeline{START_CAL, KEYS};
  ButtonEdges edges;
  long cycles = 0;

  bool same(const char *what, bool old_result, bool new_result) {
    const bool equal =
        old_result == new_result && old_w.events == new_w.events && old_w.key == new_w.key &&
        old_w.flick == new_w.flick && old_w.bars == new_w.bars &&
        old_w.wait_centre == new_w.wait_centre && old_w.refused_push == new_w.refused_push &&
        old_w.button == new_w.button && old_w.select == new_w.select &&
        old_w.count == new_w.count && old_w.spent == new_w.spent &&
        std::bit_cast<uint32_t>(old_w.smoothed) == std::bit_cast<uint32_t>(new_w.smoothed);
    if (!equal) {
      std::printf("%s %ld differs: key %u/%u flick %u/%u events %zu/%zu\n", what, cycles,
                  static_cast<unsigned>(old_w.key), static_cast<unsigned>(new_w.key),
                  static_cast<unsigned>(old_w.flick), static_cast<unsigned>(new_w.flick),
                  old_w.events.size(), new_w.events.size());
    }
    return equal;
  }
  bool cycle(const Inputs &in, const RawReadsMv &raw) {
    ++cycles;
    old_w.in = in;
    new_w.in = in;
    old_w.events.clear();
    new_w.events.clear();
    const bool old_result = legacy_cycle(old_w, raw);
    const bool new_result = new_cycle(pipeline, new_w, raw);
    return same("cycle", old_result, new_result);
  }
  bool edge(const Inputs &in, int64_t now_us, bool active) {
    old_w.in = in;
    new_w.in = in;
    old_w.now_us = now_us;
    new_w.now_us = now_us;
    legacy_edge(old_w, active);
    new_edge(edges, new_w, active);
    return same("edge", true, true);
  }
  void both(void (*change)(World &)) {
    change(old_w);
    change(new_w);
  }
};

Pair &pair() {
  static Pair p;
  return p;
}

/// Settings and modes that change now and then, as they do in use.
Inputs random_inputs(std::mt19937 &rng, Inputs in) {
  const auto one_in = [&rng](unsigned n) { return rng() % n == 0; };
  if (one_in(200)) {
    in.sensitivity = static_cast<int>(rng() % 14) - 1; // and beyond its range
  }
  in.swap = one_in(300) ? !in.swap : in.swap;
  in.invert_x = one_in(300) ? !in.invert_x : in.invert_x;
  in.invert_y = one_in(300) ? !in.invert_y : in.invert_y;
  in.calibrating = one_in(in.calibrating ? 20 : 200) ? !in.calibrating : in.calibrating;
  in.takes_over = one_in(40) ? !in.takes_over : in.takes_over;
  in.push_assist = one_in(40) ? !in.push_assist : in.push_assist;
  in.start_is_button = one_in(80) ? !in.start_is_button : in.start_is_button;
  in.drives = one_in(20) ? !in.drives : in.drives;
  in.seat = one_in(15) ? static_cast<uint8_t>(rng() % 3) : in.seat;
  in.remote_key = one_in(50) ? (one_in(2) ? 0 : KEYS.down) : in.remote_key;
  in.publishes = !one_in(10);
  in.new_cal.reset();
  if (one_in(500)) {
    const float shift = static_cast<float>(rng() % 400);
    in.new_cal = CalibrationMv{.horizontal = {shift, 1500.0f + shift, 2900.0f + shift},
                               .vertical = {0.0f, 1400.0f + shift, 3000.0f},
                               .twist = {shift, 1650.0f, 3300.0f - shift}};
  }
  return in;
}

/// A hand on the stick: holds, moves, lets go, and now and then a broken read or a wild one.
struct Hand {
  std::array<float, 3> mv{1507.0f, 1510.0f, 1477.0f};
  std::array<float, 3> goal = mv;
  RawReadsMv next(std::mt19937 &rng) {
    constexpr std::array<float, 3> LET_GO{1507.0f, 1510.0f, 1477.0f};
    const auto below = [&rng](unsigned n) { return static_cast<unsigned>(rng() % n); };
    if (below(12) == 0) {
      for (size_t i = 0; i < goal.size(); ++i) {
        goal[i] = below(2) == 0 ? LET_GO[i] : static_cast<float>(below(3300));
      }
    }
    std::array<std::optional<float>, 3> read;
    for (size_t i = 0; i < mv.size(); ++i) {
      mv[i] += (goal[i] - mv[i]) * 0.5f;
      read[i] = mv[i] + static_cast<float>(below(9)) - 4.0f;
      if (below(300) == 0) {
        read[i].reset();
      } else if (below(500) == 0) {
        read[i] = below(2) == 0 ? -500.0f : 5000.0f;
      }
    }
    return {.horizontal_mv = read[0], .vertical_mv = read[1], .twist_mv = read[2]};
  }
};

RawReadsMv at(float horizontal, float vertical, float twist = 1477.0f) {
  return {.horizontal_mv = horizontal, .vertical_mv = vertical, .twist_mv = twist};
}
const RawReadsMv REST = at(1507.0f, 1510.0f);
const RawReadsMv FORWARD = at(1507.0f, 6.0f);
const RawReadsMv RIGHT = at(2971.0f, 1510.0f);

/// The pipeline on its own, for the stated cases.
struct Bench {
  World w;
  StickPipeline pipeline{START_CAL, KEYS};
  Bench() { w.smoothed = 1477.0f; }
  bool cycle(const RawReadsMv &raw) {
    w.events.clear();
    return new_cycle(pipeline, w, raw);
  }
  /// The drive command of the last cycle; empty if there was none.
  [[nodiscard]] std::optional<Position> sent(char kind = 'p') const {
    const auto e = std::ranges::find(w.events, kind, &Event::kind);
    if (e != w.events.end()) {
      return Position{std::bit_cast<float>(e->bits[0]), std::bit_cast<float>(e->bits[1]),
                      std::bit_cast<float>(e->bits[2])};
    }
    return std::nullopt;
  }
  [[nodiscard]] bool sent_centred(char kind = 'p') const {
    const auto p = sent(kind);
    return p && p->x == 0.0f && p->y == 0.0f && p->twist == 0.0f;
  }
};

} // namespace

TEST_CASE("STK-001 a million cycles of random use come out as the release's", "[stick]") {
  Pair &p = pair();
  std::mt19937 rng(20261229);
  Hand hand;
  Inputs in;
  int64_t now_us = 1'000'000;
  for (int i = 0; i < 1'000'000; ++i) {
    in = random_inputs(rng, in);
    now_us += 33'000;
    if (rng() % 15 == 0) {
      TEST_ASSERT_TRUE(p.edge(in, now_us + static_cast<int64_t>(rng() % 33'000), rng() % 2 == 0));
    }
    if (rng() % 60 == 0) { // a request to drive
      p.both([](World &w) { w.wait_centre = true; });
    }
    if (rng() % 2 == 0) { // the keypad reads
      p.both([](World &w) { w.flick = 0; });
    }
    TEST_ASSERT_TRUE(p.cycle(in, hand.next(rng)));
  }
}

TEST_CASE("STK-002 every setting and mode together, over the stick's whole travel", "[stick]") {
  Pair &p = pair();
  constexpr std::array<float, 9> MV{-200.0f, 0.0f,    700.0f,  1380.0f, 1500.0f,
                                    1640.0f, 2300.0f, 2965.0f, 3600.0f};
  for (unsigned bits = 0; bits < 512; ++bits) {
    Inputs in;
    in.swap = (bits & 1U) != 0;
    in.invert_x = (bits & 2U) != 0;
    in.invert_y = (bits & 4U) != 0;
    in.calibrating = (bits & 8U) != 0;
    in.takes_over = (bits & 16U) != 0;
    in.push_assist = (bits & 32U) != 0;
    in.start_is_button = (bits & 64U) != 0;
    in.drives = (bits & 128U) != 0;
    in.seat = (bits & 256U) != 0 ? 1 : 0;
    for (const float h : MV) {
      for (const float v : MV) {
        TEST_ASSERT_TRUE(p.cycle(in, at(h, v, 1477.0f + h - v)));
      }
    }
  }
}

TEST_CASE("STK-003 the button's edges come out as the release's, bounce included", "[stick]") {
  Pair &p = pair();
  std::mt19937 rng(7);
  Inputs in;
  int64_t now_us = 100'000'000'000;
  for (int i = 0; i < 200'000; ++i) {
    in = random_inputs(rng, in);
    constexpr std::array<int64_t, 8> GAPS{100,     5'000,   30'000,  30'001,
                                          200'000, 499'999, 500'000, 900'000};
    now_us += GAPS[rng() % GAPS.size()];
    TEST_ASSERT_TRUE(p.edge(in, now_us, rng() % 2 == 0));
  }
}

TEST_CASE("STK-004 reads that are not numbers come out as the release's", "[stick]") {
  Pair &p = pair();
  const float nan = std::numeric_limits<float>::quiet_NaN();
  const float inf = std::numeric_limits<float>::infinity();
  Inputs in;
  in.drives = true;
  for (const float bad : {nan, inf, -inf}) {
    TEST_ASSERT_TRUE(p.cycle(in, at(bad, 1510.0f)));
    TEST_ASSERT_TRUE(p.cycle(in, at(1507.0f, bad)));
    TEST_ASSERT_TRUE(p.cycle(in, REST));
  }
}

TEST_CASE("STK-010 the stick drives only when the gate is open", "[stick]") {
  Bench b;
  TEST_ASSERT_TRUE(b.cycle(FORWARD));
  TEST_ASSERT_TRUE(b.sent_centred());
  b.w.in.drives = true;
  TEST_ASSERT_TRUE(b.cycle(FORWARD));
  TEST_ASSERT_FLOAT_WITHIN(0.001f, 1.0f, b.sent()->y);
  TEST_ASSERT_EQUAL_FLOAT(0.0f, b.sent()->x);
}

TEST_CASE("STK-011 a push held since the request to drive never drives", "[stick]") {
  Bench b;
  b.w.in.drives = true;
  b.w.wait_centre = true;
  for (int i = 0; i < 100; ++i) {
    TEST_ASSERT_TRUE(b.cycle(FORWARD));
    TEST_ASSERT_TRUE(b.sent_centred());
  }
  TEST_ASSERT_TRUE(b.cycle(REST));
  TEST_ASSERT_TRUE(b.cycle(FORWARD));
  TEST_ASSERT_FLOAT_WITHIN(0.001f, 1.0f, b.sent()->y);
}

TEST_CASE("STK-012 a calibration run sends a centred stick and holds no key", "[stick]") {
  Bench b;
  b.w.in.drives = true;
  b.w.in.calibrating = true;
  TEST_ASSERT_TRUE(b.cycle(FORWARD));
  TEST_ASSERT_TRUE(b.sent_centred());
  TEST_ASSERT_EQUAL_UINT32(0, b.w.key);
}

TEST_CASE("STK-013 in AUTONOMOUS the stick goes out whatever else holds it", "[stick]") {
  Bench b;
  b.w.in.takes_over = true;
  b.w.in.calibrating = true;
  b.w.wait_centre = true;
  TEST_ASSERT_TRUE(b.cycle(FORWARD));
  TEST_ASSERT_FLOAT_WITHIN(0.001f, 1.0f, b.sent()->y);
}

TEST_CASE("STK-014 a failed read publishes nothing", "[stick]") {
  Bench b;
  b.w.in.drives = true;
  b.w.in.seat = 1;
  for (int axis = 0; axis < 3; ++axis) {
    RawReadsMv raw = FORWARD;
    (axis == 0 ? raw.horizontal_mv : axis == 1 ? raw.vertical_mv : raw.twist_mv).reset();
    TEST_ASSERT_FALSE(b.cycle(raw));
    TEST_ASSERT_TRUE(b.w.events.empty());
  }
}

TEST_CASE("STK-015 the seat stick stops with ten centred samples", "[stick]") {
  Bench b;
  b.w.in.seat = 1;
  TEST_ASSERT_TRUE(b.cycle(FORWARD));
  TEST_ASSERT_FLOAT_WITHIN(0.001f, 1.0f, b.sent('s')->y);
  TEST_ASSERT_TRUE(b.sent_centred()); // the drive topic stays centred
  b.w.in.seat = 0;
  for (int i = 0; i < hmi::stick::SEAT_STOP_SAMPLES; ++i) {
    TEST_ASSERT_TRUE(b.cycle(FORWARD));
    TEST_ASSERT_TRUE(b.sent_centred('s'));
  }
  TEST_ASSERT_TRUE(b.cycle(FORWARD));
  TEST_ASSERT_FALSE(b.sent('s').has_value());
}

TEST_CASE("STK-016 going from the seat to the swivel stops the seat first", "[stick]") {
  Bench b;
  b.w.in.seat = 1;
  TEST_ASSERT_TRUE(b.cycle(FORWARD));
  b.w.in.seat = 2;
  TEST_ASSERT_TRUE(b.cycle(FORWARD));
  TEST_ASSERT_TRUE(b.sent_centred('s'));
  TEST_ASSERT_FLOAT_WITHIN(0.001f, 1.0f, b.sent('w')->y);
}

TEST_CASE("STK-017 a calibration run stops the seat", "[stick]") {
  Bench b;
  b.w.in.seat = 1;
  TEST_ASSERT_TRUE(b.cycle(FORWARD));
  b.w.in.calibrating = true;
  TEST_ASSERT_TRUE(b.cycle(FORWARD));
  TEST_ASSERT_TRUE(b.sent_centred('s'));
}

TEST_CASE("STK-018 push assist ends on the input that starts driving, and only on it", "[stick]") {
  Bench b;
  b.w.in.push_assist = true;
  TEST_ASSERT_TRUE(b.cycle(REST));
  TEST_ASSERT_FALSE(b.sent('e').has_value());
  TEST_ASSERT_TRUE(b.cycle(at(1507.0f, 1510.0f, 2960.0f))); // a twist is movement too
  b.w.in.start_is_button = true;
  TEST_ASSERT_TRUE(b.cycle(REST));
  TEST_ASSERT_TRUE(b.cycle(FORWARD));
  TEST_ASSERT_FALSE(b.sent('e').has_value());
  TEST_ASSERT_TRUE(b.w.refused_push);
  b.w.button = true;
  TEST_ASSERT_TRUE(b.cycle(REST));
  TEST_ASSERT_TRUE(b.sent('e').has_value());
}

TEST_CASE("STK-019 a push that ends a mode moves no focus until the stick is let go", "[stick]") {
  Bench b;
  b.w.in.takes_over = true;
  TEST_ASSERT_TRUE(b.cycle(RIGHT));
  b.w.in.takes_over = false;
  TEST_ASSERT_TRUE(b.cycle(RIGHT));
  TEST_ASSERT_EQUAL_UINT32(0, b.w.key);
  TEST_ASSERT_TRUE(b.cycle(REST));
  TEST_ASSERT_TRUE(b.cycle(RIGHT));
  TEST_ASSERT_EQUAL_UINT32(KEYS.right, b.w.key);
  TEST_ASSERT_EQUAL_UINT32(KEYS.right, b.w.flick);
}

TEST_CASE("STK-020 a new calibration is used from the sample it arrives with", "[stick]") {
  Bench b;
  b.w.in.drives = true;
  b.w.in.new_cal = CalibrationMv{.horizontal = {11.0f, 1507.0f, 2971.0f},
                                 .vertical = {6.0f, 2000.0f, 2962.0f},
                                 .twist = {10.0f, 1477.0f, 2960.0f}};
  TEST_ASSERT_TRUE(b.cycle(at(1507.0f, 2000.0f)));
  TEST_ASSERT_TRUE(b.sent_centred());
}

TEST_CASE("STK-021 a corner is no faster than straight ahead", "[stick]") {
  Bench b;
  b.w.in.drives = true;
  TEST_ASSERT_TRUE(b.cycle(at(2971.0f, 6.0f)));
  const Position p = *b.sent();
  TEST_ASSERT_FLOAT_WITHIN(0.001f, 1.0f, std::hypot(p.x, p.y));
}

TEST_CASE("STK-030 the axes swap before they are mirrored", "[stick]") {
  const Position p = hmi::stick::mount({0.25f, 0.5f, 0.75f}, true, true, false);
  TEST_ASSERT_EQUAL_FLOAT(-0.5f, p.x);
  TEST_ASSERT_EQUAL_FLOAT(0.25f, p.y);
  TEST_ASSERT_EQUAL_FLOAT(0.75f, p.twist);
}

TEST_CASE("STK-031 sensitivity 1 to 10 sets the thresholds, and is kept in range", "[stick]") {
  TEST_ASSERT_FLOAT_WITHIN(1e-6f, 0.30f, hmi::stick::key_thresholds(1).engage);
  TEST_ASSERT_FLOAT_WITHIN(1e-6f, 0.15f, hmi::stick::key_thresholds(1).release);
  TEST_ASSERT_FLOAT_WITHIN(1e-6f, 0.01f, hmi::stick::key_thresholds(10).engage);
  TEST_ASSERT_EQUAL_FLOAT(hmi::stick::key_thresholds(1).engage,
                          hmi::stick::key_thresholds(-3).engage);
  TEST_ASSERT_EQUAL_FLOAT(hmi::stick::key_thresholds(10).engage,
                          hmi::stick::key_thresholds(99).engage);
}

TEST_CASE("STK-032 between its thresholds a key stays as it was", "[stick]") {
  constexpr hmi::stick::KeyThresholds T{.engage = 0.2f, .release = 0.1f};
  constexpr Position BETWEEN{0.0f, -0.15f, 0.0f};
  TEST_ASSERT_FALSE(hmi::stick::key_engaged(false, false, BETWEEN, T));
  TEST_ASSERT_TRUE(hmi::stick::key_engaged(true, false, BETWEEN, T));
  TEST_ASSERT_TRUE(hmi::stick::key_engaged(false, false, {0.0f, -0.21f, 0.0f}, T));
  TEST_ASSERT_FALSE(hmi::stick::key_engaged(true, false, {0.09f, 0.0f, 0.0f}, T));
}

TEST_CASE("STK-033 the larger axis gives the key, and a tie goes sideways", "[stick]") {
  TEST_ASSERT_EQUAL_UINT32(KEYS.right, hmi::stick::key_direction({0.5f, 0.4f, 0.0f}, KEYS));
  TEST_ASSERT_EQUAL_UINT32(KEYS.left, hmi::stick::key_direction({-0.5f, 0.5f, 0.0f}, KEYS));
  TEST_ASSERT_EQUAL_UINT32(KEYS.up, hmi::stick::key_direction({0.4f, 0.5f, 0.0f}, KEYS));
  TEST_ASSERT_EQUAL_UINT32(KEYS.down, hmi::stick::key_direction({0.4f, -0.5f, 0.0f}, KEYS));
}

TEST_CASE("STK-040 a press under half a second selects, a longer one does not", "[stick]") {
  ButtonEdges edges;
  static_cast<void>(edges.press(1'000'000, false));
  TEST_ASSERT_TRUE(edges.release(1'499'999).select);
  static_cast<void>(edges.press(2'000'000, false));
  TEST_ASSERT_FALSE(edges.release(2'500'000).select);
}

TEST_CASE("STK-041 a press that ends a mode does not select", "[stick]") {
  ButtonEdges edges;
  static_cast<void>(edges.press(1'000'000, true));
  TEST_ASSERT_TRUE(edges.spent());
  TEST_ASSERT_FALSE(edges.release(1'100'000).select);
  static_cast<void>(edges.press(2'000'000, false));
  TEST_ASSERT_FALSE(edges.spent());
}

TEST_CASE("STK-042 only the counter is debounced", "[stick]") {
  ButtonEdges edges;
  TEST_ASSERT_TRUE(edges.press(1'000'000, false).count);
  TEST_ASSERT_TRUE(edges.release(1'010'000).select);
  TEST_ASSERT_FALSE(edges.press(1'030'000, false).count);
  TEST_ASSERT_TRUE(edges.press(1'030'001, false).count);
}
