#pragma once

#include "midiseq/Song.hpp"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

namespace midiseq {

// Single-worker background Song compiler (Stage 3) with latest-wins coalescing
// and an order guard preventing stale async results from overwriting newer
// synchronous engine.setSequence() transitions (e.g. Play / Load / Audition).
class AsyncSongCompiler {
public:
    using ResultCallback = std::function<void(uint64_t generation,
                                              SequenceData&& seq,
                                              const Song::CompileStats& stats)>;

    explicit AsyncSongCompiler(ResultCallback on_ready = {});
    ~AsyncSongCompiler();

    AsyncSongCompiler(const AsyncSongCompiler&) = delete;
    AsyncSongCompiler& operator=(const AsyncSongCompiler&) = delete;
    AsyncSongCompiler(AsyncSongCompiler&&) = delete;
    AsyncSongCompiler& operator=(AsyncSongCompiler&&) = delete;

    void setResultCallback(ResultCallback on_ready);

    void start();
    void stop();

    uint64_t submitSong(Song snapshot, bool looping = true);
    uint64_t submitBlockAudition(Song snapshot, std::string block_id, bool looping = true);
    uint64_t cancelPending();

    // Runs a synchronous compile/apply lambda while holding the apply guard and
    // cancelling any older pending/in-flight async result so ordering is strict.
    void applyWithOrderGuard(const std::function<void()>& fn);

    void waitIdle();

    uint64_t latestGeneration() const noexcept { return latest_generation_.load(std::memory_order_acquire); }
    uint64_t completedGeneration() const noexcept { return completed_generation_.load(std::memory_order_acquire); }
    uint64_t jobsSubmitted() const noexcept { return jobs_submitted_.load(std::memory_order_relaxed); }
    uint64_t jobsCompiled() const noexcept { return jobs_compiled_.load(std::memory_order_relaxed); }
    uint64_t jobsCoalesced() const noexcept { return jobs_coalesced_.load(std::memory_order_relaxed); }
    bool isBusy() const noexcept;

private:
    struct Job {
        uint64_t generation = 0;
        bool is_block_audition = false;
        bool looping = true;
        std::string block_id;
        Song song;
    };

    void workerLoop();

    mutable std::mutex mutex_;
    std::mutex apply_mutex_;
    std::condition_variable cv_;
    std::condition_variable idle_cv_;

    ResultCallback on_ready_;
    std::optional<Job> pending_job_;
    std::thread worker_;
    bool running_ = false;
    bool stop_requested_ = false;
    bool in_flight_ = false;

    std::atomic<uint64_t> latest_generation_{0};
    std::atomic<uint64_t> completed_generation_{0};
    std::atomic<uint64_t> jobs_submitted_{0};
    std::atomic<uint64_t> jobs_compiled_{0};
    std::atomic<uint64_t> jobs_coalesced_{0};
};

}  // namespace midiseq
