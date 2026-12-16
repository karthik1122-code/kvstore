// A reader-writer lock that does not starve the writer.
//
// std::shared_mutex on glibc wraps a pthread rwlock that prefers readers by
// default. Under a steady stream of readers a waiting writer can be held off
// indefinitely, which is exactly what a read-heavy key-value store produces.
// Asking for writer preference where the platform offers it fixes that, and
// the type still satisfies SharedMutex so std::shared_lock works unchanged.
#ifndef KVSTORE_RWLOCK_H
#define KVSTORE_RWLOCK_H

#include <pthread.h>

namespace kvstore {

class RwLock {
 public:
  RwLock() {
    pthread_rwlockattr_t attributes;
    pthread_rwlockattr_init(&attributes);
#ifdef __GLIBC__
    pthread_rwlockattr_setkind_np(
        &attributes, PTHREAD_RWLOCK_PREFER_WRITER_NONRECURSIVE_NP);
#endif
    pthread_rwlock_init(&lock_, &attributes);
    pthread_rwlockattr_destroy(&attributes);
  }
  ~RwLock() { pthread_rwlock_destroy(&lock_); }
  RwLock(const RwLock&) = delete;
  RwLock& operator=(const RwLock&) = delete;

  void lock() { pthread_rwlock_wrlock(&lock_); }
  void unlock() { pthread_rwlock_unlock(&lock_); }
  void lock_shared() { pthread_rwlock_rdlock(&lock_); }
  void unlock_shared() { pthread_rwlock_unlock(&lock_); }

 private:
  pthread_rwlock_t lock_{};
};

}  // namespace kvstore

#endif  // KVSTORE_RWLOCK_H
