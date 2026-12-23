// WebAssembly in a page has one thread, and its standard library ships without
// std::mutex or std::shared_lock. These stand-ins let the store compile unchanged. Included only
// by the browser build (see web/build.sh).
#pragma once
#include <condition_variable>
#include <mutex>
#include <shared_mutex>
#if defined(_LIBCPP_HAS_THREADS) && !_LIBCPP_HAS_THREADS
namespace std {
struct mutex {
  void lock() {}
  void unlock() {}
  bool try_lock() { return true; }
};
struct condition_variable {
  template <class Lock> void wait(Lock&) {}
  void notify_all() {}
  void notify_one() {}
};
template <class Lock> struct shared_lock {
  explicit shared_lock(Lock& l) : lock(l) { lock.lock_shared(); }
  ~shared_lock() { lock.unlock_shared(); }
  Lock& lock;
};
}  // namespace std
#endif
