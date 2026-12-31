#pragma once

#if defined(__linux__)
#include <pthread.h>
#else
#include <mutex>
#endif

namespace midiseq {

// BasicLockable mutex wrapper enabling PTHREAD_PRIO_INHERIT on Linux so a
// SCHED_FIFO sequencer thread blocking on a lock held by a lower-priority GUI
// thread temporarily boosts the holder instead of suffering unbounded priority inversion.
class PiMutex {
public:
    PiMutex() noexcept {
#if defined(__linux__)
        pthread_mutexattr_t attr;
        if (pthread_mutexattr_init(&attr) == 0) {
            const int t_rc = pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_NORMAL);
            const int p_rc = pthread_mutexattr_setprotocol(&attr, PTHREAD_PRIO_INHERIT);
            if (t_rc == 0 && p_rc == 0 && pthread_mutex_init(&mtx_, &attr) == 0) {
                pi_enabled_ = true;
                pthread_mutexattr_destroy(&attr);
                return;
            }
            pthread_mutexattr_destroy(&attr);
        }
        pthread_mutex_init(&mtx_, nullptr);
        pi_enabled_ = false;
#endif
    }

    ~PiMutex() noexcept {
#if defined(__linux__)
        pthread_mutex_destroy(&mtx_);
#endif
    }

    PiMutex(const PiMutex&) = delete;
    PiMutex& operator=(const PiMutex&) = delete;
    PiMutex(PiMutex&&) = delete;
    PiMutex& operator=(PiMutex&&) = delete;

    void lock() noexcept {
#if defined(__linux__)
        pthread_mutex_lock(&mtx_);
#else
        mtx_.lock();
#endif
    }

    bool try_lock() noexcept {
#if defined(__linux__)
        return pthread_mutex_trylock(&mtx_) == 0;
#else
        return mtx_.try_lock();
#endif
    }

    void unlock() noexcept {
#if defined(__linux__)
        pthread_mutex_unlock(&mtx_);
#else
        mtx_.unlock();
#endif
    }

    bool piEnabled() const noexcept { return pi_enabled_; }

private:
#if defined(__linux__)
    pthread_mutex_t mtx_{};
#else
    std::mutex mtx_;
#endif
    bool pi_enabled_ = false;
};

}  // namespace midiseq
