#pragma once
// Forced in front of every file of base_sim.wasm (clang -include): the wasm32-wasi libc++ is built
// without threads (_LIBCPP_HAS_NO_THREADS), so <mutex> declares no mutex or lock types. The page's
// worker runs the rig on one thread, so locks have nothing to guard: these do nothing.
#include <mutex>
#if defined(_LIBCPP_HAS_NO_THREADS)
namespace std {
struct mutex {
  void lock() {}
  void unlock() {}
  bool try_lock() { return true; }
};
struct recursive_mutex : mutex {};
template <class M> class lock_guard {
public:
  explicit lock_guard(M &) {}
  lock_guard(const lock_guard &) = delete;
  lock_guard &operator=(const lock_guard &) = delete;
};
template <class M> class unique_lock {
public:
  explicit unique_lock(M &m) : m_(&m) {}
  void lock() { owns_ = true; }
  void unlock() { owns_ = false; }
  bool owns_lock() const { return owns_; }
  explicit operator bool() const { return owns_; }
  M *mutex() const { return m_; }
private:
  M *m_;
  bool owns_{true};
};
} // namespace std
#endif
