#include "midiseq/AsyncSongCompiler.hpp"

#if defined(__linux__)
#include <pthread.h>
#include <sched.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

namespace midiseq {

namespace {

void setBackgroundCompilerPriority() noexcept {
#if defined(__linux__)
    sched_param sp{};
    sp.sched_priority = 0;
    pthread_setschedparam(pthread_self(), SCHED_BATCH, &sp);
    const pid_t tid = static_cast<pid_t>(syscall(SYS_gettid));
    if (tid > 0) {
        setpriority(PRIO_PROCESS, static_cast<id_t>(tid), 10);
    }
#endif
}

}  // namespace

AsyncSongCompiler::AsyncSongCompiler(ResultCallback on_ready) : on_ready_(std::move(on_ready)) {}

AsyncSongCompiler::~AsyncSongCompiler() {
    stop();
}

void AsyncSongCompiler::setResultCallback(ResultCallback on_ready) {
    std::lock_guard<std::mutex> lock(apply_mutex_);
    on_ready_ = std::move(on_ready);
}

void AsyncSongCompiler::start() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (running_) {
        return;
    }
    stop_requested_ = false;
    running_ = true;
    worker_ = std::thread([this] { workerLoop(); });
}

void AsyncSongCompiler::stop() {
    std::thread to_join;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!running_) {
            return;
        }
        stop_requested_ = true;
        pending_job_.reset();
        latest_generation_.fetch_add(1, std::memory_order_acq_rel);
        to_join = std::move(worker_);
        running_ = false;
    }
    cv_.notify_all();
    idle_cv_.notify_all();
    if (to_join.joinable()) {
        to_join.join();
    }
}

uint64_t AsyncSongCompiler::submitSong(Song snapshot, bool looping) {
    uint64_t gen = 0;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!running_ || stop_requested_) {
            return latest_generation_.load(std::memory_order_acquire);
        }
        if (pending_job_.has_value()) {
            jobs_coalesced_.fetch_add(1, std::memory_order_relaxed);
        }
        gen = latest_generation_.fetch_add(1, std::memory_order_acq_rel) + 1;
        jobs_submitted_.fetch_add(1, std::memory_order_relaxed);
        pending_job_ = Job{gen, false, looping, {}, std::move(snapshot)};
    }
    cv_.notify_one();
    return gen;
}

uint64_t AsyncSongCompiler::submitBlockAudition(Song snapshot, std::string block_id, bool looping) {
    uint64_t gen = 0;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!running_ || stop_requested_) {
            return latest_generation_.load(std::memory_order_acquire);
        }
        if (pending_job_.has_value()) {
            jobs_coalesced_.fetch_add(1, std::memory_order_relaxed);
        }
        gen = latest_generation_.fetch_add(1, std::memory_order_acq_rel) + 1;
        jobs_submitted_.fetch_add(1, std::memory_order_relaxed);
        pending_job_ = Job{gen, true, looping, std::move(block_id), std::move(snapshot)};
    }
    cv_.notify_one();
    return gen;
}

uint64_t AsyncSongCompiler::cancelPending() {
    uint64_t gen = 0;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (pending_job_.has_value()) {
            jobs_coalesced_.fetch_add(1, std::memory_order_relaxed);
            pending_job_.reset();
        }
        gen = latest_generation_.fetch_add(1, std::memory_order_acq_rel) + 1;
    }
    idle_cv_.notify_all();
    return gen;
}

void AsyncSongCompiler::applyWithOrderGuard(const std::function<void()>& fn) {
    std::lock_guard<std::mutex> apply_lock(apply_mutex_);
    cancelPending();
    if (fn) {
        fn();
    }
}

void AsyncSongCompiler::waitIdle() {
    std::unique_lock<std::mutex> lock(mutex_);
    idle_cv_.wait(lock, [this] { return !pending_job_.has_value() && !in_flight_; });
}

bool AsyncSongCompiler::isBusy() const noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    return pending_job_.has_value() || in_flight_;
}

void AsyncSongCompiler::workerLoop() {
    setBackgroundCompilerPriority();
    while (true) {
        Job job;
        {
            std::unique_lock<std::mutex> lock(mutex_);
            cv_.wait(lock, [this] { return stop_requested_ || pending_job_.has_value(); });
            if (stop_requested_) {
                in_flight_ = false;
                idle_cv_.notify_all();
                return;
            }
            job = std::move(*pending_job_);
            pending_job_.reset();
            in_flight_ = true;
        }

        // Skip stale job before doing compile work if a newer generation already arrived.
        SequenceData seq;
        Song::CompileStats stats;
        bool did_compile = false;
        if (job.generation == latest_generation_.load(std::memory_order_acquire)) {
            if (job.is_block_audition) {
                seq = job.song.compileBlockAuditionSequence(job.block_id, job.looping);
            } else {
                seq = job.song.compileToSequence(job.looping);
            }
            stats = job.song.lastCompileStats();
            jobs_compiled_.fetch_add(1, std::memory_order_relaxed);
            did_compile = true;
        }

        if (did_compile) {
            std::lock_guard<std::mutex> apply_lock(apply_mutex_);
            bool should_deliver = false;
            {
                std::lock_guard<std::mutex> lock(mutex_);
                should_deliver = (!stop_requested_ &&
                                  job.generation == latest_generation_.load(std::memory_order_acquire));
            }
            if (should_deliver && on_ready_) {
                on_ready_(job.generation, std::move(seq), stats);
                completed_generation_.store(job.generation, std::memory_order_release);
            }
        }

        {
            std::lock_guard<std::mutex> lock(mutex_);
            in_flight_ = false;
        }
        idle_cv_.notify_all();
    }
}

}  // namespace midiseq
