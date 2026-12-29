// L1 tests of components/drive_session.
//
// DRV-001..003  the release's code (legacy_drive.cpp, verbatim) and hmi::drive side by side: the
//               same user, MIB and clock, and everything that comes out equal
// DRV-010..029  what must hold about asking to drive and stopping, each stated on its own
// DRV-030..033  what follows from the MIB's state

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <random>
#include <utility>

#include "drive_session/drive_session.hpp"
#include "legacy_drive.hpp"
#include "test_case.hpp"

namespace {

using drive_test::Event;
using drive_test::Inputs;
using drive_test::LINK_CONNECTED;
using drive_test::Op;
using drive_test::Seen;
using hmi::drive::ANSWER_US;
using hmi::drive::DriveSession;
using hmi::drive::GIVE_UP_US;
using hmi::drive::MibView;
using hmi::drive::Refusal;
using hmi::drive::Screen;
using rammp::DriveRequest;
using rammp::MibSystemState;

/// The banner and its dwell, as the release numbers them.
std::pair<int, int> banner(Refusal why) {
  switch (why) {
  case Refusal::DRIVE:
    return {1, 3000};
  case Refusal::SEAT:
    return {2, 3000};
  case Refusal::DRIVE_NOT_GRANTED:
    return {3, 3000};
  case Refusal::DRIVE_STOPPED:
    return {4, 3000};
  case Refusal::EXIT:
    return {5, 2000};
  case Refusal::DRIVE_LOST:
    return {6, 3000};
  case Refusal::PUSH_ASSIST:
    return {8, 3000};
  }
  return {-1, -1};
}

/// The rest of the firmware for hmi::drive: the same stand-ins legacy_drive.cpp has.
class NewSide final : public hmi::drive::DriveHost {
public:
  Inputs in;
  Seen seen;
  DriveSession session{*this};

  void run(const Inputs &inputs, Op op) {
    in = inputs;
    switch (op) {
    case Op::TICK:
      session.tick();
      break;
    case Op::UNLOCK_HOLD:
      if (session.can_ask_to_drive()) {
        session.ask_to_drive();
      }
      break;
    case Op::UNLOCK_CALL:
      session.ask_to_drive();
      break;
    case Op::EXIT_HOLD:
      session.ask_to_stop(false);
      break;
    case Op::MENU_KEY:
      if (seen.menu) {
        set_menu(false);
      } else if (!session.menu_key_waits()) {
        set_menu(true);
      }
      break;
    case Op::HOME_KEY:
      if (!session.home_refused()) {
        go_home();
      }
      break;
    case Op::PROFILE:
      session.republish();
      break;
    case Op::PUSH_ASSIST_TILE:
      session.ask_for_push_assist();
      go_home();
      break;
    case Op::PUSH_ASSIST_EXIT:
      session.exit_push_assist();
      break;
    case Op::WRONG_INPUT:
      session.refuse_input();
      break;
    case Op::TIMER:
      if (std::exchange(seen.timer, false)) {
        load(Screen::DRIVE, true);
      }
      break;
    case Op::SHOWN:
      if (fading_) {
        arrive(fading_in_);
      }
      break;
    case Op::GO_SEAT:
      arrive(Screen::SEAT);
      break;
    case Op::GO_SEAT_CONTROL:
      arrive(Screen::SEAT_CONTROL);
      break;
    case Op::GO_OTHER:
      arrive(Screen::OTHER);
      break;
    case Op::COUNT:
      break;
    }
  }
  Seen take() {
    Seen out = seen;
    seen.events.clear();
    seen.wait_centre = false;
    return out;
  }

  int64_t now_us() override { return in.now_us; }
  MibView mib() override {
    return {.connected = in.link == LINK_CONNECTED,
            .estopped = in.estop != 0,
            .state = static_cast<MibSystemState>(in.mib_state)};
  }
  Screen screen() override { return seen.screen; }
  bool menu_open() override { return seen.menu; }
  bool locked() override { return seen.locked; }
  bool ring_waiting() override { return seen.ring_waiting; }
  void publish(DriveRequest request, bool push_assist) override {
    seen.events.push_back({'P', static_cast<int>(request), push_assist ? 1 : 0});
  }
  void wait_for_stick_centre() override { seen.wait_centre = true; }
  void set_stick_gate(bool drives, bool moves_seat) override {
    seen.drives = drives;
    seen.seat = !moves_seat ? 0 : in.swivel ? 2 : 1;
  }
  void ring_rest() override {
    seen.ring_waiting = false;
    seen.ring_open = false;
  }
  void ring_wait() override { seen.ring_waiting = true; }
  void ring_open() override {
    seen.ring_waiting = false;
    seen.ring_open = true;
    seen.events.push_back({'C', 1, 0});
  }
  void set_locked(bool locked) override { seen.locked = locked; }
  void load_locked_screen() override { load(Screen::LOCKED, false); }
  void start_drive_screen_timer() override { seen.timer = true; }
  void cancel_drive_screen_timer() override { seen.timer = false; }
  void go_home() override {
    set_menu(false);
    load(seen.locked ? Screen::LOCKED : Screen::DRIVE, true);
  }
  void open_menu_on_arrival(bool open) override { seen.menu_on_arrival = open; }
  void open_menu_here() override { set_menu(true); }
  void raise_banner(Refusal why) override {
    const auto [which, ms] = banner(why);
    seen.events.push_back({'B', which, ms});
  }
  void refusal_feedback() override { seen.events.push_back({'F', 0, 0}); }

private:
  void set_menu(bool open) {
    if (seen.menu != open) {
      seen.menu = open;
      seen.events.push_back({'M', open ? 1 : 0, 0});
      session.update_stick_gate();
    }
  }
  void arrive(Screen screen) {
    seen.screen = screen;
    fading_ = false;
    set_menu(false);
    if (std::exchange(seen.menu_on_arrival, false)) {
      set_menu(true);
    }
    session.update_stick_gate();
  }
  void load(Screen screen, bool fade) {
    seen.events.push_back({'S', static_cast<int>(screen), fade ? 1 : 0});
    if (fade) {
      fading_ = true;
      fading_in_ = screen;
    } else {
      arrive(screen);
    }
  }
  bool fading_ = false;
  Screen fading_in_ = Screen::LOCKED;
};

/// The time both sides have reached. The cases share one HMI, in any order, and its clock never
/// goes back.
int64_t reached_us = 5'000'000;

/// Kept for the whole program: the release's code has its state in statics.
NewSide &new_side() {
  static NewSide side;
  return side;
}

/// How often each thing happened, so a run that never got anywhere does not pass.
struct Tally {
  std::array<long, 9> banners{};
  long unlocks = 0;
  long enables = 0;
  long menus = 0;
  long relocks = 0;
  void add(const Seen &seen) {
    for (const Event &e : seen.events) {
      if (e.kind == 'B') {
        ++banners[static_cast<size_t>(e.a)];
      }
      unlocks += e.kind == 'C' ? 1 : 0;
      menus += e.kind == 'M' && e.a == 1 ? 1 : 0;
      relocks += e == Event{'S', static_cast<int>(Screen::LOCKED), 0} ? 1 : 0;
      enables += e.kind == 'P' && e.a == 1 ? 1 : 0;
    }
  }
};

bool both(const Inputs &in, Op op, Tally *tally = nullptr) {
  static long steps = 0;
  ++steps;
  TEST_ASSERT_TRUE_MESSAGE(in.now_us >= reached_us, "the clock went back");
  reached_us = in.now_us;
  drive_test::legacy_do(in, op);
  new_side().run(in, op);
  const Seen was = drive_test::legacy_seen();
  const Seen is = new_side().take();
  if (was == is) {
    if (tally != nullptr) {
      tally->add(is);
    }
    return true;
  }
  std::printf("step %ld, op %d, MIB %d, link %d: differs\n", steps, static_cast<int>(op),
              in.mib_state, in.link);
  for (const Seen *s : {&was, &is}) {
    std::printf("  screen %d menu %d locked %d ring %d%d timer %d gate %d%d centre %d arrival %d:",
                static_cast<int>(s->screen), s->menu, s->locked, s->ring_waiting, s->ring_open,
                s->timer, s->drives, s->seat, s->wait_centre, s->menu_on_arrival);
    for (const Event &e : s->events) {
      std::printf(" %c(%d,%d)", e.kind, e.a, e.b);
    }
    std::printf("\n");
  }
  return false;
}

/// hmi::drive on its own, for the stated cases.
struct Bench {
  NewSide side;
  Inputs in{.now_us = 10'000'000,
            .mib_state = static_cast<int>(MibSystemState::IDLE),
            .link = LINK_CONNECTED};
  Seen seen;
  void run(Op op) {
    side.run(in, op);
    seen = side.take();
  }
  void mib(MibSystemState state) { in.mib_state = static_cast<int>(state); }
  void after(int64_t us) { in.now_us += us; }
  [[nodiscard]] int count(const Event &event) const {
    return static_cast<int>(std::ranges::count(seen.events, event));
  }
  /// Asked, granted, and the Drive screen up.
  void drive() {
    run(Op::UNLOCK_HOLD);
    mib(MibSystemState::ENABLED);
    run(Op::TICK);
    run(Op::TIMER);
    run(Op::SHOWN);
  }
};

constexpr Event ENABLE{'P', 1, 0};
constexpr Event DISABLE{'P', 0, 0};
constexpr Event FEEDBACK{'F', 0, 0};
Event raised(Refusal why) {
  const auto [which, ms] = banner(why);
  return {'B', which, ms};
}

} // namespace

TEST_CASE("DRV-001 a user, a MIB and a clock at random come out as the release's", "[drive]") {
  std::mt19937 rng(20261229);
  const auto one_in = [&rng](unsigned n) { return rng() % n == 0; };
  Inputs in{.now_us = reached_us, .mib_state = 1, .link = LINK_CONNECTED};
  Tally tally;
  for (int i = 0; i < 1'500'000; ++i) {
    // A MIB that mostly does as it is asked, and now and then as it likes.
    if (one_in(12)) {
      constexpr std::array<int, 14> STATES{0, 1, 1, 1, 1, 2, 2, 2, 3, 4, 5, 6, 7, 7};
      in.mib_state = one_in(200) ? 9 : STATES[rng() % STATES.size()];
    }
    in.link = one_in(60) ? static_cast<int>(rng() % 5) : one_in(8) ? LINK_CONNECTED : in.link;
    in.estop = one_in(80) ? static_cast<int>(rng() % 5) : one_in(8) ? 0 : in.estop;
    in.swivel = one_in(50) ? !in.swivel : in.swivel;
    Op op = Op::TICK;
    if (one_in(3)) {
      op = static_cast<Op>(rng() % static_cast<unsigned>(Op::COUNT));
      in.now_us += static_cast<int64_t>(rng() % 100'000);
    } else {
      in.now_us += 250'000;
    }
    TEST_ASSERT_TRUE(both(in, op, &tally));
  }
  std::printf("unlocks %ld, relocks %ld, ENABLEs %ld, menus %ld, banners", tally.unlocks,
              tally.relocks, tally.enables, tally.menus);
  for (const int which : {1, 2, 3, 4, 5, 6, 8}) {
    std::printf(" %d:%ld", which, tally.banners[static_cast<size_t>(which)]);
    TEST_ASSERT_GREATER_THAN(100, tally.banners[static_cast<size_t>(which)]);
  }
  std::printf("\n");
  TEST_ASSERT_GREATER_THAN(1000, tally.unlocks);
  TEST_ASSERT_GREATER_THAN(1000, tally.relocks);
  TEST_ASSERT_GREATER_THAN(1000, tally.enables);
  TEST_ASSERT_GREATER_THAN(1000, tally.menus);
}

TEST_CASE("DRV-002 every operation in every state, one after another", "[drive]") {
  Inputs in{.now_us = reached_us};
  for (int state = 0; state <= 8; ++state) {
    for (int next = 0; next <= 8; ++next) {
      for (const int link : {0, LINK_CONNECTED}) {
        for (const int estop : {0, 2}) {
          for (int first = 0; first < static_cast<int>(Op::COUNT); ++first) {
            for (int second = 0; second < static_cast<int>(Op::COUNT); ++second) {
              in.mib_state = state;
              in.link = LINK_CONNECTED;
              in.estop = 0;
              in.now_us += 250'000;
              TEST_ASSERT_TRUE(both(in, Op::TICK));
              TEST_ASSERT_TRUE(both(in, static_cast<Op>(first)));
              in.mib_state = next;
              in.link = link;
              in.estop = estop;
              in.now_us += 250'000;
              TEST_ASSERT_TRUE(both(in, Op::TICK));
              TEST_ASSERT_TRUE(both(in, static_cast<Op>(second)));
              in.now_us += 1'000'000;
              TEST_ASSERT_TRUE(both(in, Op::TICK));
            }
          }
        }
      }
    }
  }
}

TEST_CASE("DRV-003 the windows end on the same microsecond", "[drive]") {
  Inputs in{.now_us = reached_us, .mib_state = 1, .link = LINK_CONNECTED};
  constexpr std::array<Op, 5> ASKS{Op::UNLOCK_CALL, Op::EXIT_HOLD, Op::PUSH_ASSIST_TILE,
                                   Op::PUSH_ASSIST_EXIT, Op::MENU_KEY};
  for (const Op ask : ASKS) {
    for (const int state : {1, 2, 7}) {
      for (const int64_t window : {ANSWER_US, GIVE_UP_US, int64_t{500'000}}) {
        for (const int64_t off : {-1, 0, 1}) {
          in.mib_state = state;
          in.now_us += 10'000'000;
          TEST_ASSERT_TRUE(both(in, Op::TICK));
          TEST_ASSERT_TRUE(both(in, ask));
          Inputs later = in;
          later.now_us += window + off;
          TEST_ASSERT_TRUE(both(later, ask == Op::PUSH_ASSIST_EXIT ? ask : Op::TICK));
          TEST_ASSERT_TRUE(both(later, Op::TICK));
          in = later;
        }
      }
    }
  }
}

TEST_CASE("DRV-010 at rest it is locked, asks for nothing and the stick is shut", "[drive]") {
  Bench b;
  for (int i = 0; i < 100; ++i) {
    b.after(250'000);
    b.run(Op::TICK);
    TEST_ASSERT_TRUE(b.seen.events.empty());
    TEST_ASSERT_TRUE(b.seen.locked);
    TEST_ASSERT_FALSE(b.seen.drives);
  }
}

TEST_CASE("DRV-011 asking sends ENABLE once and unlocks nothing by itself", "[drive]") {
  Bench b;
  b.run(Op::UNLOCK_HOLD);
  TEST_ASSERT_EQUAL_INT(1, b.count(ENABLE));
  TEST_ASSERT_TRUE(b.seen.wait_centre);
  TEST_ASSERT_TRUE(b.seen.ring_waiting);
  TEST_ASSERT_TRUE(b.seen.locked);
  b.run(Op::UNLOCK_CALL); // held on: already asked
  TEST_ASSERT_TRUE(b.seen.events.empty());
}

TEST_CASE("DRV-012 a MIB that is not ready is not asked", "[drive]") {
  for (const int state : {0, 3, 4, 6, 7}) {
    Bench b;
    b.in.mib_state = state;
    b.run(Op::UNLOCK_CALL);
    TEST_ASSERT_EQUAL_INT(0, b.count(ENABLE));
    TEST_ASSERT_EQUAL_INT(1, b.count(raised(Refusal::DRIVE)));
    TEST_ASSERT_EQUAL_INT(1, b.count(FEEDBACK));
  }
  Bench estopped;
  estopped.in.estop = 1;
  estopped.run(Op::UNLOCK_CALL);
  TEST_ASSERT_EQUAL_INT(0, estopped.count(ENABLE));
  Bench silent;
  silent.in.link = 0;
  silent.run(Op::UNLOCK_CALL);
  TEST_ASSERT_EQUAL_INT(0, silent.count(ENABLE));
}

TEST_CASE("DRV-013 the stick's gate opens only on the Drive screen with the menu shut", "[drive]") {
  Bench b;
  b.run(Op::UNLOCK_HOLD);
  b.mib(MibSystemState::ENABLED);
  b.run(Op::TICK);
  TEST_ASSERT_FALSE(b.seen.locked);
  TEST_ASSERT_FALSE(b.seen.drives); // unlocked, still on the Locked screen
  b.run(Op::TIMER);
  TEST_ASSERT_FALSE(b.seen.drives); // fading in
  b.run(Op::SHOWN);
  TEST_ASSERT_TRUE(b.seen.drives);
  b.run(Op::GO_OTHER);
  TEST_ASSERT_FALSE(b.seen.drives);
}

TEST_CASE("DRV-014 no answer: told at 750 ms, the request taken back at 2 s", "[drive]") {
  Bench b;
  b.run(Op::UNLOCK_HOLD);
  b.after(ANSWER_US - 1);
  b.run(Op::TICK);
  TEST_ASSERT_TRUE(b.seen.events.empty());
  b.after(1);
  b.run(Op::TICK);
  TEST_ASSERT_EQUAL_INT(1, b.count(raised(Refusal::DRIVE_NOT_GRANTED)));
  b.after(GIVE_UP_US - ANSWER_US);
  b.run(Op::TICK);
  TEST_ASSERT_EQUAL_INT(1, b.count(DISABLE));
  TEST_ASSERT_FALSE(b.seen.ring_waiting);
  b.after(GIVE_UP_US);
  b.run(Op::TICK);
  TEST_ASSERT_TRUE(b.seen.events.empty());
}

TEST_CASE("DRV-015 the chair stopping by itself locks at once and says why", "[drive]") {
  Bench b;
  b.drive();
  b.mib(MibSystemState::ERROR);
  b.run(Op::TICK);
  TEST_ASSERT_TRUE(b.seen.locked);
  TEST_ASSERT_FALSE(b.seen.drives);
  TEST_ASSERT_TRUE(b.seen.screen == Screen::LOCKED);
  TEST_ASSERT_EQUAL_INT(1, b.count(raised(Refusal::DRIVE_STOPPED)));
}

TEST_CASE("DRV-016 losing the link while driving locks, shuts the stick and says so", "[drive]") {
  Bench b;
  b.drive();
  b.in.link = 0;
  b.run(Op::TICK);
  TEST_ASSERT_TRUE(b.seen.locked);
  TEST_ASSERT_FALSE(b.seen.drives);
  TEST_ASSERT_EQUAL_INT(1, b.count(raised(Refusal::DRIVE_LOST)));
}

TEST_CASE("DRV-017 an e-stop's own banner is enough", "[drive]") {
  Bench b;
  b.drive();
  b.in.estop = 2;
  b.mib(MibSystemState::ESTOP);
  b.run(Op::TICK);
  TEST_ASSERT_TRUE(b.seen.locked);
  TEST_ASSERT_FALSE(b.seen.drives);
  TEST_ASSERT_EQUAL_INT(0, b.count(raised(Refusal::DRIVE_STOPPED)));
}

TEST_CASE("DRV-018 a stop that was asked for needs no banner", "[drive]") {
  Bench b;
  b.drive();
  b.run(Op::EXIT_HOLD);
  TEST_ASSERT_EQUAL_INT(1, b.count(DISABLE));
  TEST_ASSERT_FALSE(b.seen.locked); // the chair still drives
  b.mib(MibSystemState::IDLE);
  b.run(Op::TICK);
  TEST_ASSERT_TRUE(b.seen.locked);
  TEST_ASSERT_FALSE(b.seen.menu);
  TEST_ASSERT_EQUAL_INT(0, b.count(raised(Refusal::DRIVE_STOPPED)));
}

TEST_CASE("DRV-019 a refused stop says so once and stays on Drive", "[drive]") {
  Bench b;
  b.drive();
  b.run(Op::EXIT_HOLD);
  b.after(ANSWER_US);
  b.run(Op::TICK);
  TEST_ASSERT_EQUAL_INT(1, b.count(raised(Refusal::EXIT)));
  TEST_ASSERT_TRUE(b.seen.screen == Screen::DRIVE);
  b.after(ANSWER_US);
  b.run(Op::TICK);
  TEST_ASSERT_TRUE(b.seen.events.empty());
}

TEST_CASE("DRV-020 the menu key while driving stops first, then opens the menu", "[drive]") {
  Bench b;
  b.drive();
  b.run(Op::MENU_KEY);
  TEST_ASSERT_EQUAL_INT(1, b.count(DISABLE));
  TEST_ASSERT_FALSE(b.seen.menu);
  b.run(Op::MENU_KEY); // already asked
  TEST_ASSERT_EQUAL_INT(0, b.count(DISABLE));
  b.mib(MibSystemState::IDLE);
  b.run(Op::TICK);
  TEST_ASSERT_TRUE(b.seen.menu);
  TEST_ASSERT_TRUE(b.seen.screen == Screen::LOCKED);
}

TEST_CASE("DRV-027 locked, the menu key asks for nothing, whatever the screen", "[drive]") {
  for (const Screen screen : {Screen::LOCKED, Screen::DRIVE, Screen::OTHER}) {
    Bench b;
    b.side.seen.screen = screen;
    b.run(Op::MENU_KEY);
    TEST_ASSERT_EQUAL_INT(0, b.count(DISABLE));
    TEST_ASSERT_TRUE(b.seen.menu);
  }
}

TEST_CASE("DRV-021 a stop within the unlock's second cancels the way to Drive", "[drive]") {
  Bench b;
  b.run(Op::UNLOCK_HOLD);
  b.mib(MibSystemState::ENABLED);
  b.run(Op::TICK);
  TEST_ASSERT_TRUE(b.seen.timer);
  b.mib(MibSystemState::IDLE);
  b.run(Op::TICK);
  TEST_ASSERT_FALSE(b.seen.timer);
  b.run(Op::TIMER);
  TEST_ASSERT_TRUE(b.seen.screen == Screen::LOCKED);
}

TEST_CASE("DRV-022 a seat screen without the MCB goes home, and the seat stick shuts", "[drive]") {
  Bench b;
  b.run(Op::GO_SEAT_CONTROL);
  TEST_ASSERT_EQUAL_INT(1, b.seen.seat);
  b.in.link = 0;
  b.run(Op::TICK);
  TEST_ASSERT_EQUAL_INT(0, b.seen.seat);
  TEST_ASSERT_EQUAL_INT(1, b.count(raised(Refusal::SEAT)));
  b.run(Op::SHOWN);
  TEST_ASSERT_TRUE(b.seen.screen == Screen::LOCKED);
}

TEST_CASE("DRV-023 push assist is left only through the MIB", "[drive]") {
  Bench b;
  b.run(Op::GO_OTHER);
  b.run(Op::PUSH_ASSIST_TILE);
  TEST_ASSERT_EQUAL_INT(1, b.count({'P', 0, 1}));
  b.run(Op::SHOWN);
  b.mib(MibSystemState::PUSH_ASSIST);
  b.run(Op::TICK);
  b.run(Op::HOME_KEY);
  TEST_ASSERT_EQUAL_INT(1, b.count(FEEDBACK));
  b.run(Op::MENU_KEY);
  TEST_ASSERT_EQUAL_INT(1, b.count(DISABLE));
  TEST_ASSERT_FALSE(b.seen.menu);
  b.mib(MibSystemState::IDLE);
  b.run(Op::TICK);
  TEST_ASSERT_TRUE(b.seen.menu);
}

TEST_CASE("DRV-024 the request to end push assist repeats every 500 ms, no faster", "[drive]") {
  Bench b;
  b.mib(MibSystemState::PUSH_ASSIST);
  int sent = 0;
  for (int i = 0; i < 100; ++i) { // the stick task, 3.3 s
    b.run(Op::PUSH_ASSIST_EXIT);
    sent += b.count(DISABLE);
    b.after(33'000);
  }
  TEST_ASSERT_EQUAL_INT(7, sent);
}

TEST_CASE("DRV-025 push assist never granted is told", "[drive]") {
  Bench b;
  b.run(Op::PUSH_ASSIST_TILE);
  b.after(ANSWER_US);
  b.run(Op::TICK);
  TEST_ASSERT_EQUAL_INT(1, b.count(raised(Refusal::PUSH_ASSIST)));
}

TEST_CASE("DRV-026 the gate, over every screen, menu, lock and MIB state", "[drive]") {
  for (int screen = 0; screen <= static_cast<int>(Screen::OTHER); ++screen) {
    for (const bool menu : {false, true}) {
      for (const bool locked : {false, true}) {
        for (int state = 0; state <= 7; ++state) {
          Bench b;
          b.in.mib_state = state;
          b.side.in = b.in;
          b.side.seen.screen = static_cast<Screen>(screen);
          b.side.seen.menu = menu;
          b.side.seen.locked = locked;
          b.side.session.update_stick_gate();
          const Seen seen = b.side.take();
          TEST_ASSERT_EQUAL(static_cast<Screen>(screen) == Screen::DRIVE && !menu && !locked,
                            seen.drives);
          TEST_ASSERT_EQUAL(static_cast<Screen>(screen) == Screen::SEAT_CONTROL && !menu &&
                                static_cast<MibSystemState>(state) == MibSystemState::IDLE,
                            seen.seat != 0);
        }
      }
    }
  }
}

TEST_CASE("DRV-030 only a live, unstopped IDLE, ENABLED or SHARED is ready", "[drive]") {
  for (int s = 0; s <= 255; ++s) {
    const MibView mib{
        .connected = true, .estopped = false, .state = static_cast<MibSystemState>(s)};
    TEST_ASSERT_EQUAL(s == 1 || s == 2 || s == 5, hmi::drive::mcb_ready(mib));
    TEST_ASSERT_EQUAL(s == 1, hmi::drive::seat_ready(mib));
    TEST_ASSERT_EQUAL(s == 2 || s == 5, hmi::drive::driving(mib));
    TEST_ASSERT_EQUAL(s == 4 || s == 6 || s == 7, hmi::drive::mib_mode(mib).has_value());
    MibView silent = mib;
    silent.connected = false;
    TEST_ASSERT_FALSE(hmi::drive::mcb_ready(silent) || hmi::drive::seat_ready(silent) ||
                      hmi::drive::driving(silent) || hmi::drive::mib_mode(silent).has_value());
    MibView estopped = mib;
    estopped.estopped = true;
    TEST_ASSERT_FALSE(hmi::drive::mcb_ready(estopped) || hmi::drive::seat_ready(estopped));
  }
}
