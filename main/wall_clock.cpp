#include "wall_clock.hpp"

#include <cstdlib>
#include <sys/time.h>

#include "hmi_format/topbar.hpp"
#include "m5stack-tab5.hpp"

static constexpr int64_t MAX_DRIFT_S = 2; // disagree by more and the MCB wins

bool WallClock::start(espp::Logger &logger) {
  espp::M5StackTab5 &tab5 = espp::M5StackTab5::get();
  logger.info("Initializing RTC...");
  // initialize the RTC
  if (!tab5.initialize_rtc()) {
    logger.error("Failed to initialize RTC!");
    return false;
  }

  auto current_time = std::tm{};
  if (!tab5.get_rtc_time(current_time)) {
    logger.error("Failed to get RTC time");
    return false;
  }

  // The RTC holds the MCB's local time. One that lost
  // power reads a date long gone; the clock then shows --:-- until the MCB
  // sends the time.
  if (hmi::format::clock_plausible(current_time)) {
    set(current_time);
    logger.info("RTC time {:%Y-%m-%d %H:%M:%S}", current_time);
  } else {
    logger.warn("RTC not set ({:%Y-%m-%d}); the clock waits for the MCB", current_time);
  }
  return true;
}

void WallClock::set(const std::tm &local) {
  std::tm copy = local;
  const timeval tv{.tv_sec = mktime(&copy), .tv_usec = 0};
  settimeofday(&tv, nullptr);
  valid_ = true;
}

void WallClock::note_mib_time(const rammp::MibStatus &status) {
  if (status.epoch_s <= 0) {
    return; // 0: the MCB does not know the time
  }
  // epoch_s is UTC; the TopBar shows the wall clock where the chair is, so the
  // MIB's own offset comes off the wire with it. TZ is unset, which makes
  // localtime_r and mktime the identity, so the system clock holds local time.
  const time_t mcb =
      static_cast<time_t>(status.epoch_s + static_cast<int64_t>(status.utc_offset_min) * 60);
  std::tm t{};
  if (localtime_r(&mcb, &t) == nullptr || !hmi::format::clock_plausible(t)) {
    return;
  }
  if (valid_ && std::llabs(static_cast<int64_t>(mcb - time(nullptr))) <= MAX_DRIFT_S) {
    return;
  }
  set(t);
  espp::Logger clock_logger({.tag = "clock", .level = espp::Logger::Verbosity::INFO});
  if (espp::M5StackTab5::get().set_rtc_time(t)) {
    clock_logger.info("set from the MCB: {:%Y-%m-%d %H:%M:%S}", t);
  } else {
    clock_logger.warn("set from the MCB, but the RTC write failed");
  }
}
