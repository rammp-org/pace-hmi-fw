// A deterministic scheduler for the whole-app host test: every std::thread and FreeRTOS task
// is a real thread, but exactly one runs at a time, and time is simulated. It moves only when
// every task waits, so a run takes the same path, to the microsecond, every time.
//
// sched.cpp replaces the pthread, sleep and clock calls libstdc++ makes, so the firmware's
// std::thread, std::mutex, std::condition_variable and std::chrono need no change.
#pragma once

#include <cstdint>

namespace sched {

inline constexpr int64_t FOREVER = INT64_MAX;

/// Microseconds since the start of the run.
int64_t now_us();
/// Let every other task run for `us`.
void sleep_us(int64_t us);
/// Wait until wake(object) or `until_us`. True = woken.
bool wait_on(const void *object, int64_t until_us);
/// Wake one waiter of `object`, or all.
void wake(const void *object, bool all);
/// The calling task's priority among tasks that are ready at the same moment.
void set_priority(int priority);
/// The priority of the threads the calling task makes from here on (esp_pthread_set_cfg).
void set_new_thread_priority(int priority);
/// A task's handle: its Fiber, opaque.
void *self();
void start(void (*entry)(void *), void *arg, int priority, void **handle);
/// Set the wall clock (settimeofday does this too).
void set_wall_clock(int64_t unix_us);
/// Moves every mutex hand-over by a seeded amount: other legal interleavings.
void set_jitter(uint64_t seed);

} // namespace sched
