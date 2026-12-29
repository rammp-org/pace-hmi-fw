#include "sched.hpp"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <dlfcn.h>
#include <pthread.h>
#include <semaphore.h>
#include <sys/time.h>
#include <unistd.h>
#include <vector>

namespace {

enum class State : uint8_t { READY, WAITING, DONE };

struct Fiber {
  int id = 0;
  int priority = 5;
  int new_thread_priority = 5; // IDF's default
  sem_t baton{};               // posted when this one may run
  State state = State::READY;
  uint64_t ready_seq = 0;       // first ready, first run (within a priority)
  const void *object = nullptr; // what it waits on
  int64_t wake_us = sched::FOREVER;
  uint64_t wait_seq = 0;
  bool woken = false;
  void *(*entry)(void *) = nullptr;
  void (*plain_entry)(void *) = nullptr;
  void *arg = nullptr;
  void *result = nullptr;
  pthread_t thread{};
};

// Never destroyed: threads outlive main's statics.
std::vector<Fiber *> &fibers() {
  static auto *all = new std::vector<Fiber *>;
  return *all;
}
int64_t clock_us = 0;
int64_t wall_offset_us = 0; // wall clock = clock_us + this
uint64_t sequence = 0;
uint64_t jitter_state = 0;
uint64_t reads_without_wait = 0;
thread_local Fiber *current = nullptr;

template <class F> F real(const char *name) {
  void *p = dlsym(RTLD_NEXT, name);
  if (p == nullptr) {
    std::abort();
  }
  return reinterpret_cast<F>(p);
}

Fiber *me() {
  if (current == nullptr) { // the main thread, on its first call
    if (!fibers().empty()) {
      static const char kText[] = "sched: a thread this scheduler did not start\n";
      (void)!write(2, kText, sizeof(kText) - 1);
      _exit(3);
    }
    current = new Fiber;
    sem_init(&current->baton, 0, 0);
    fibers().push_back(current);
  }
  return current;
}

void make_ready(Fiber *f, bool woken) {
  f->state = State::READY;
  f->woken = woken;
  f->object = nullptr;
  f->wake_us = sched::FOREVER;
  f->ready_seq = ++sequence;
}

Fiber *pick() {
  for (;;) {
    Fiber *best = nullptr;
    for (Fiber *f : fibers()) {
      if (f->state == State::READY &&
          (best == nullptr || f->priority > best->priority ||
           (f->priority == best->priority && f->ready_seq < best->ready_seq))) {
        best = f;
      }
    }
    if (best != nullptr) {
      return best;
    }
    int64_t next = sched::FOREVER;
    for (const Fiber *f : fibers()) {
      if (f->state == State::WAITING) {
        next = std::min(next, f->wake_us);
      }
    }
    if (next == sched::FOREVER) {
      dprintf(2, "sched: deadlock at %lld us\n", static_cast<long long>(clock_us));
      for (const Fiber *f : fibers()) {
        dprintf(2, "  task %d state %d on %p\n", f->id, static_cast<int>(f->state), f->object);
      }
      _exit(3);
    }
    clock_us = std::max(clock_us, next);
    for (Fiber *f : fibers()) { // in creation order
      if (f->state == State::WAITING && f->wake_us <= clock_us) {
        make_ready(f, false);
      }
    }
  }
}

// Hands the baton on. Returns when this fiber is picked again.
void reschedule() {
  reads_without_wait = 0;
  Fiber *self = me();
  Fiber *next = pick();
  if (next == self) {
    return;
  }
  sem_post(&next->baton);
  if (self->state == State::DONE) {
    return; // the thread is about to end
  }
  while (sem_wait(&self->baton) != 0) {
  }
}

bool block(const void *object, int64_t until_us) {
  Fiber *self = me();
  self->state = State::WAITING;
  self->object = object;
  self->wake_us = until_us == sched::FOREVER ? until_us : std::max(until_us, clock_us);
  self->wait_seq = ++sequence;
  self->woken = false;
  reschedule();
  return self->woken;
}

void *run_fiber(void *p) {
  auto *f = static_cast<Fiber *>(p);
  current = f;
  while (sem_wait(&f->baton) != 0) {
  }
  if (f->entry != nullptr) {
    f->result = f->entry(f->arg);
  } else {
    f->plain_entry(f->arg);
  }
  f->state = State::DONE;
  sched::wake(f, true);
  reschedule();
  return f->result;
}

Fiber *spawn(void *(*entry)(void *), void (*plain)(void *), void *arg, int priority) {
  me();
  auto *f = new Fiber;
  f->id = static_cast<int>(fibers().size());
  f->priority = priority;
  f->entry = entry;
  f->plain_entry = plain;
  f->arg = arg;
  sem_init(&f->baton, 0, 0);
  f->ready_seq = ++sequence;
  static const auto create =
      real<int (*)(pthread_t *, const pthread_attr_t *, void *(*)(void *), void *)>(
          "pthread_create");
  pthread_attr_t attr;
  pthread_attr_init(&attr);
  pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
  if (create(&f->thread, &attr, run_fiber, f) != 0) {
    std::abort();
  }
  pthread_attr_destroy(&attr);
  fibers().push_back(f);
  return f;
}

int64_t to_us(const timespec &t) { return t.tv_sec * 1'000'000LL + (t.tv_nsec + 999) / 1000; }

timespec to_timespec(int64_t us) {
  return {static_cast<time_t>(us / 1'000'000), static_cast<long>(us % 1'000'000) * 1000};
}

// Our own state in the caller's pthread_mutex_t: zero = free, as the static initialisers leave
// it. __kind is glibc's, which says whether it is recursive.
int &owner_of(pthread_mutex_t *m) { return m->__data.__owner; }
unsigned &depth_of(pthread_mutex_t *m) { return m->__data.__count; }
bool recursive(const pthread_mutex_t *m) {
  return (m->__data.__kind & 3) == PTHREAD_MUTEX_RECURSIVE_NP;
}

} // namespace

namespace sched {
int64_t now_us() { return clock_us; }
void sleep_us(int64_t us) { block(nullptr, clock_us + std::max<int64_t>(us, 0)); }
bool wait_on(const void *object, int64_t until_us) { return block(object, until_us); }
void wake(const void *object, bool all) {
  for (;;) {
    Fiber *first = nullptr;
    for (Fiber *f : fibers()) {
      if (f->state == State::WAITING && f->object == object && object != nullptr &&
          (first == nullptr || f->priority > first->priority ||
           (f->priority == first->priority && f->wait_seq < first->wait_seq))) {
        first = f;
      }
    }
    if (first == nullptr) {
      return;
    }
    make_ready(first, true);
    if (!all) {
      return;
    }
  }
}
void set_priority(int priority) { me()->priority = priority; }
void set_new_thread_priority(int priority) { me()->new_thread_priority = priority; }
void *self() { return me(); }
void start(void (*entry)(void *), void *arg, int priority, void **handle) {
  Fiber *f = spawn(nullptr, entry, arg, priority);
  if (handle != nullptr) {
    *handle = f;
  }
}
void set_wall_clock(int64_t unix_us) { wall_offset_us = unix_us - clock_us; }
void set_jitter(uint64_t seed) { jitter_state = seed; }
} // namespace sched

// ---- what libstdc++ and the firmware call ------------------------------------------------
extern "C" {

int pthread_create(pthread_t *thread, const pthread_attr_t *, void *(*entry)(void *), void *arg) {
  *thread = reinterpret_cast<pthread_t>(spawn(entry, nullptr, arg, me()->new_thread_priority));
  return 0;
}
int pthread_join(pthread_t thread, void **result) {
  auto *f = reinterpret_cast<Fiber *>(thread);
  while (f->state != State::DONE) {
    block(f, sched::FOREVER);
  }
  if (result != nullptr) {
    *result = f->result;
  }
  return 0;
}
int pthread_detach(pthread_t) { return 0; }
int pthread_setschedparam(pthread_t, int, const sched_param *) { return 0; }

int pthread_mutex_trylock(pthread_mutex_t *m) {
  const int id = me()->id + 1;
  if (owner_of(m) == 0) {
    owner_of(m) = id;
    depth_of(m) = 1;
    return 0;
  }
  if (owner_of(m) == id && recursive(m)) {
    depth_of(m)++;
    return 0;
  }
  return EBUSY;
}
int pthread_mutex_lock(pthread_mutex_t *m) {
  if (jitter_state != 0 && owner_of(m) == 0) { // xorshift: now and then another task goes first
    jitter_state ^= jitter_state << 13;
    jitter_state ^= jitter_state >> 7;
    jitter_state ^= jitter_state << 17;
    if (jitter_state % 97 == 0) {
      block(nullptr, clock_us + static_cast<int64_t>(jitter_state >> 32) % 700);
    }
  }
  while (pthread_mutex_trylock(m) != 0) {
    if (owner_of(m) == me()->id + 1) {
      dprintf(2, "sched: task %d locks a mutex it holds\n", me()->id);
      _exit(3);
    }
    block(m, sched::FOREVER);
  }
  return 0;
}
int pthread_mutex_unlock(pthread_mutex_t *m) {
  if (--depth_of(m) == 0) {
    owner_of(m) = 0;
    sched::wake(m, false);
  }
  return 0;
}

// cppcheck-suppress constParameterPointer ; POSIX fixes the signature
int pthread_cond_clockwait(pthread_cond_t *c, pthread_mutex_t *m, clockid_t clock,
                           const timespec *until) {
  const int64_t at = to_us(*until) - (clock == CLOCK_REALTIME ? wall_offset_us : 0);
  pthread_mutex_unlock(m);
  // cppcheck-suppress knownConditionTrueFalse ; another thread sets it while this one waits
  const int result = block(c, at) ? 0 : ETIMEDOUT;
  pthread_mutex_lock(m);
  return result;
}
int pthread_cond_timedwait(pthread_cond_t *c, pthread_mutex_t *m, const timespec *until) {
  return pthread_cond_clockwait(c, m, CLOCK_REALTIME, until);
}
// cppcheck-suppress constParameterPointer ; POSIX fixes the signature
int pthread_cond_wait(pthread_cond_t *c, pthread_mutex_t *m) {
  pthread_mutex_unlock(m);
  block(c, sched::FOREVER);
  pthread_mutex_lock(m);
  return 0;
}
// cppcheck-suppress constParameterPointer ; POSIX fixes the signature
int pthread_cond_signal(pthread_cond_t *c) {
  sched::wake(c, false);
  return 0;
}
// cppcheck-suppress constParameterPointer ; POSIX fixes the signature
int pthread_cond_broadcast(pthread_cond_t *c) {
  sched::wake(c, true);
  return 0;
}

int nanosleep(const timespec *t, timespec *) {
  sched::sleep_us(to_us(*t));
  return 0;
}
int clock_nanosleep(clockid_t clock, int flags, const timespec *t, timespec *) {
  if ((flags & TIMER_ABSTIME) != 0) {
    block(nullptr, to_us(*t) - (clock == CLOCK_REALTIME ? wall_offset_us : 0));
  } else {
    sched::sleep_us(to_us(*t));
  }
  return 0;
}
int usleep(useconds_t us) {
  sched::sleep_us(us);
  return 0;
}
int sched_yield() {
  sched::sleep_us(0);
  return 0;
}

int clock_gettime(clockid_t clock, timespec *t) {
  if (++reads_without_wait > 50'000'000) {
    dprintf(2, "sched: a task polls the clock without ever waiting\n");
    _exit(3);
  }
  *t = to_timespec(clock_us + (clock == CLOCK_REALTIME ? wall_offset_us : 0));
  return 0;
}
int gettimeofday(timeval *t, void *) {
  const timespec s = to_timespec(clock_us + wall_offset_us);
  *t = {s.tv_sec, s.tv_nsec / 1000};
  return 0;
}
time_t time(time_t *out) {
  const time_t t = (clock_us + wall_offset_us) / 1'000'000;
  if (out != nullptr) {
    *out = t;
  }
  return t;
}
int settimeofday(const timeval *t, const struct timezone *) {
  sched::set_wall_clock(t->tv_sec * 1'000'000LL + t->tv_usec);
  return 0;
}

} // extern "C"
