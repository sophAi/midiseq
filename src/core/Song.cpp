#include "midiseq/Song.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <mutex>
#include <queue>
#include <thread>
#include <unordered_map>
#include <unordered_set>

#if defined(__linux__)
#include <pthread.h>
#include <sched.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

namespace midiseq {

struct Song::BlockRenderCache {
    struct Entry {
        MidiBlock::RenderFingerprint fp;
        std::shared_ptr<const MidiBlock::RenderedBlockData> data;
    };
    std::mutex mutex;
    std::unordered_map<std::string, Entry> entries;
    Song::CompileStats stats;
};

namespace {

void setBackgroundCompileThreadPriority() noexcept {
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

// Fixed reusable worker pool for parallel multi-block FX rendering (Stage 2).
// Calling thread also participates in draining batch work items to avoid stalling or deadlocks.
class BlockRenderWorkerPool {
public:
    static BlockRenderWorkerPool& instance() {
        static BlockRenderWorkerPool pool;
        return pool;
    }

    size_t workerCount() const noexcept { return worker_count_; }

    void parallelFor(size_t count, const std::function<void(size_t)>& fn) {
        if (count == 0) return;
        if (count == 1 || worker_count_ <= 1) {
            for (size_t i = 0; i < count; ++i) {
                fn(i);
            }
            return;
        }

        auto batch = std::make_shared<Batch>(fn, count);
        {
            std::lock_guard<std::mutex> lock(mutex_);
            queue_.push(batch);
        }
        cv_.notify_all();

        // Calling thread helps execute items until the whole batch completes.
        drainBatch(*batch);

        std::unique_lock<std::mutex> done_lock(batch->done_mtx);
        batch->done_cv.wait(done_lock, [&batch] {
            return batch->done_count.load(std::memory_order_acquire) >= batch->count;
        });
    }

private:
    struct Batch {
        Batch(const std::function<void(size_t)>& f, size_t n) : fn(&f), count(n) {}
        const std::function<void(size_t)>* fn;
        size_t count;
        std::atomic<size_t> next_idx{0};
        std::atomic<size_t> done_count{0};
        std::mutex done_mtx;
        std::condition_variable done_cv;
    };

    static void drainBatch(Batch& batch) {
        while (true) {
            const size_t idx = batch.next_idx.fetch_add(1, std::memory_order_relaxed);
            if (idx >= batch.count) {
                break;
            }
            (*batch.fn)(idx);
            if (batch.done_count.fetch_add(1, std::memory_order_acq_rel) + 1 >= batch.count) {
                std::lock_guard<std::mutex> lock(batch.done_mtx);
                batch.done_cv.notify_all();
            }
        }
    }

    BlockRenderWorkerPool() {
        size_t target = 1;
        if (const char* env = std::getenv("MIDISEQ_COMPILE_THREADS"); env && *env != '\0') {
            char* end = nullptr;
            const long parsed = std::strtol(env, &end, 10);
            if (end != env && parsed >= 1) {
                target = std::clamp<size_t>(static_cast<size_t>(parsed), 1, 16);
            }
        }
        if (target == 1 && !std::getenv("MIDISEQ_COMPILE_THREADS")) {
            const unsigned hw = std::thread::hardware_concurrency();
            if (hw <= 1) {
                worker_count_ = 1;
                return;
            }
            target = std::clamp<size_t>(static_cast<size_t>(hw) / 2, 2, 4);
        }
        worker_count_ = target;
        if (worker_count_ <= 1) {
            return;
        }
        const size_t spawned = worker_count_ - 1;  // calling thread participates as the Nth worker
        workers_.reserve(spawned);
        for (size_t i = 0; i < spawned; ++i) {
            workers_.emplace_back([this] { workerLoop(); });
        }
    }

    ~BlockRenderWorkerPool() {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            stopping_ = true;
        }
        cv_.notify_all();
        for (auto& t : workers_) {
            if (t.joinable()) {
                t.join();
            }
        }
    }

    void workerLoop() {
        setBackgroundCompileThreadPriority();
        while (true) {
            std::shared_ptr<Batch> batch;
            {
                std::unique_lock<std::mutex> lock(mutex_);
                cv_.wait(lock, [this] { return stopping_ || !queue_.empty(); });
                if (stopping_ && queue_.empty()) {
                    return;
                }
                batch = queue_.front();
                if (batch->next_idx.load(std::memory_order_relaxed) >= batch->count) {
                    queue_.pop();
                    continue;
                }
            }
            drainBatch(*batch);
            {
                std::lock_guard<std::mutex> lock(mutex_);
                while (!queue_.empty() &&
                       queue_.front()->next_idx.load(std::memory_order_relaxed) >= queue_.front()->count) {
                    queue_.pop();
                }
            }
        }
    }

    size_t worker_count_ = 1;
    std::mutex mutex_;
    std::condition_variable cv_;
    std::queue<std::shared_ptr<Batch>> queue_;
    std::vector<std::thread> workers_;
    bool stopping_ = false;
};

}  // namespace

Song::Song() : render_cache_(std::make_shared<BlockRenderCache>()) {
    for (uint8_t ch = 0; ch < kNumChannels; ++ch) {
        tracks[ch].channel = ch;
        tracks[ch].name = (ch == 9) ? "GM Drums" : ("Track " + std::to_string(ch + 1));
    }
}

Song::CompileStats Song::lastCompileStats() const noexcept {
    if (!render_cache_) {
        return {};
    }
    std::lock_guard<std::mutex> lock(render_cache_->mutex);
    return render_cache_->stats;
}

void Song::clearRenderCache() const noexcept {
    if (!render_cache_) {
        return;
    }
    std::lock_guard<std::mutex> lock(render_cache_->mutex);
    render_cache_->entries.clear();
    render_cache_->stats = {};
}

MidiBlock& Song::createBlock(const std::string& id,
                             const std::string& name,
                             uint8_t default_channel,
                             Tick length_ticks,
                             int lpb) {
    MidiBlock block(id, name.empty() ? id : name, default_channel, length_ticks, lpb);
    auto [it, inserted] = blocks.insert_or_assign(id, std::move(block));
    (void)inserted;
    if (std::find(block_order.begin(), block_order.end(), id) == block_order.end()) {
        block_order.push_back(id);
    }
    return it->second;
}

MidiBlock* Song::findBlock(const std::string& id) {
    auto it = blocks.find(id);
    return (it != blocks.end()) ? &it->second : nullptr;
}

const MidiBlock* Song::findBlock(const std::string& id) const {
    auto it = blocks.find(id);
    return (it != blocks.end()) ? &it->second : nullptr;
}

MidiBlock* Song::cloneBlockUnique(const std::string& src_id, const std::string& new_id) {
    const MidiBlock* src = findBlock(src_id);
    if (!src || new_id.empty()) {
        return nullptr;
    }
    MidiBlock copy = *src;
    copy.id = new_id;
    auto [it, inserted] = blocks.insert_or_assign(new_id, std::move(copy));
    (void)inserted;
    if (std::find(block_order.begin(), block_order.end(), new_id) == block_order.end()) {
        block_order.push_back(new_id);
    }
    return &it->second;
}

size_t Song::addStep(Tick length_ticks, const std::string& label) {
    SongStep step;
    step.length_ticks = std::max<Tick>(1, length_ticks);
    step.label = label.empty() ? ("Step " + std::to_string(steps.size() + 1)) : label;
    steps.push_back(std::move(step));
    return steps.size() - 1;
}

bool Song::setCell(size_t step_idx, uint8_t channel, const std::string& block_id) {
    if (step_idx >= steps.size() || channel >= kNumChannels) {
        return false;
    }
    steps[step_idx].block_ids[channel] = block_id;
    return true;
}

std::string Song::getCell(size_t step_idx, uint8_t channel) const {
    if (step_idx >= steps.size() || channel >= kNumChannels) {
        return {};
    }
    return steps[step_idx].block_ids[channel];
}

Tick Song::totalLengthTicks() const noexcept {
    if (!clips.empty()) {
        Tick max_end = 0;
        for (const auto& clip : clips) {
            const MidiBlock* blk = findBlock(clip.block_id);
            const Tick natural_len = (blk && blk->length_ticks > 0) ? blk->length_ticks : 0;
            const Tick clip_len = (clip.length_ticks > 0) ? clip.length_ticks : natural_len;
            const Tick end = std::max<Tick>(0, clip.start_tick) + std::max<Tick>(0, clip_len);
            if (end > max_end) {
                max_end = end;
            }
        }
        return max_end;
    }

    Tick total = 0;
    for (const auto& step : steps) {
        total += std::max<Tick>(0, step.length_ticks);
    }
    return total;
}

uint64_t Song::addClip(uint8_t track,
                       const std::string& block_id,
                       Tick start_tick,
                       Tick length_ticks,
                       uint8_t lane) {
    TrackClip clip;
    clip.id = next_clip_id_++;
    clip.track = static_cast<uint8_t>(std::min<int>(track, kNumChannels - 1));
    clip.lane = static_cast<uint8_t>(std::min<int>(lane, kMaxLanesPerTrack - 1));
    clip.block_id = block_id;
    clip.start_tick = std::max<Tick>(0, start_tick);
    clip.length_ticks = std::max<Tick>(0, length_ticks);
    tracks[clip.track].lane_count = std::max<uint8_t>(
        std::max<uint8_t>(1, tracks[clip.track].lane_count),
        static_cast<uint8_t>(clip.lane + 1));
    clips.push_back(std::move(clip));
    return clips.back().id;
}

uint64_t Song::insertClipWithId(const TrackClip& clip) {
    TrackClip copy = clip;
    if (copy.id == 0) {
        copy.id = next_clip_id_++;
    } else if (copy.id >= next_clip_id_) {
        next_clip_id_ = copy.id + 1;
    }
    copy.track = static_cast<uint8_t>(std::min<int>(copy.track, kNumChannels - 1));
    copy.lane = static_cast<uint8_t>(std::min<int>(copy.lane, kMaxLanesPerTrack - 1));
    copy.start_tick = std::max<Tick>(0, copy.start_tick);
    copy.length_ticks = std::max<Tick>(0, copy.length_ticks);
    tracks[copy.track].lane_count = std::max<uint8_t>(
        std::max<uint8_t>(1, tracks[copy.track].lane_count),
        static_cast<uint8_t>(copy.lane + 1));
    clips.push_back(std::move(copy));
    return clips.back().id;
}

bool Song::removeClip(uint64_t clip_id) {
    const size_t old_size = clips.size();
    clips.erase(
        std::remove_if(clips.begin(), clips.end(),
                       [clip_id](const TrackClip& c) { return c.id == clip_id; }),
        clips.end());
    return clips.size() != old_size;
}

TrackClip* Song::findClip(uint64_t clip_id) noexcept {
    for (auto& c : clips) {
        if (c.id == clip_id) {
            return &c;
        }
    }
    return nullptr;
}

const TrackClip* Song::findClip(uint64_t clip_id) const noexcept {
    for (const auto& c : clips) {
        if (c.id == clip_id) {
            return &c;
        }
    }
    return nullptr;
}

bool Song::moveResizeClip(uint64_t clip_id,
                          uint8_t new_track,
                          Tick new_start_tick,
                          Tick new_length_ticks,
                          int new_lane) {
    TrackClip* c = findClip(clip_id);
    if (!c) {
        return false;
    }
    c->track = static_cast<uint8_t>(std::min<int>(new_track, kNumChannels - 1));
    if (new_lane >= 0) {
        c->lane = static_cast<uint8_t>(std::min<int>(new_lane, kMaxLanesPerTrack - 1));
    } else {
        const uint8_t max_lane = static_cast<uint8_t>(std::max<uint8_t>(1, tracks[c->track].lane_count) - 1);
        c->lane = std::min<uint8_t>(c->lane, max_lane);
    }
    tracks[c->track].lane_count = std::max<uint8_t>(
        std::max<uint8_t>(1, tracks[c->track].lane_count),
        static_cast<uint8_t>(c->lane + 1));
    c->start_tick = std::max<Tick>(0, new_start_tick);
    c->length_ticks = std::max<Tick>(0, new_length_ticks);
    return true;
}

void Song::normalizeMarkers() {
    uint64_t max_id = 0;
    for (auto& m : markers) {
        m.tick = std::max<Tick>(0, m.tick);
        m.color_rgb &= 0xFFFFFFu;
        if (m.id > max_id) {
            max_id = m.id;
        }
    }
    if (next_marker_id_ <= max_id) {
        next_marker_id_ = max_id + 1;
    }
    for (auto& m : markers) {
        if (m.id == 0) {
            m.id = next_marker_id_++;
        }
    }
    std::stable_sort(markers.begin(), markers.end(),
                     [](const TimelineMarker& a, const TimelineMarker& b) {
                         if (a.tick != b.tick) return a.tick < b.tick;
                         return a.id < b.id;
                     });
}

uint64_t Song::upsertMarker(Tick tick,
                            const std::string& name,
                            uint32_t color_rgb,
                            bool show_vertical_line) {
    const Tick t = std::max<Tick>(0, tick);
    for (auto& m : markers) {
        if (m.tick == t) {
            m.name = name;
            m.color_rgb = color_rgb & 0xFFFFFFu;
            m.show_vertical_line = show_vertical_line;
            if (m.id == 0) {
                m.id = next_marker_id_++;
            }
            normalizeMarkers();
            return m.id;
        }
    }
    const uint64_t id = next_marker_id_++;
    markers.push_back({id, t, name, color_rgb & 0xFFFFFFu, show_vertical_line});
    normalizeMarkers();
    return id;
}

bool Song::removeMarkerAtTick(Tick tick) {
    const Tick t = std::max<Tick>(0, tick);
    const size_t old_sz = markers.size();
    markers.erase(
        std::remove_if(markers.begin(), markers.end(),
                       [t](const TimelineMarker& m) { return m.tick == t; }),
        markers.end());
    return markers.size() != old_sz;
}

bool Song::removeMarkerById(uint64_t id) {
    if (id == 0) return false;
    const size_t old_sz = markers.size();
    markers.erase(
        std::remove_if(markers.begin(), markers.end(),
                       [id](const TimelineMarker& m) { return m.id == id; }),
        markers.end());
    return markers.size() != old_sz;
}

bool Song::toggleVerticalLineAtTick(Tick tick, uint32_t default_color_rgb) {
    const Tick t = std::max<Tick>(0, tick);
    for (auto it = markers.begin(); it != markers.end(); ++it) {
        if (it->tick == t) {
            if (!it->name.empty()) {
                it->show_vertical_line = !it->show_vertical_line;
            } else {
                markers.erase(it);
            }
            return true;
        }
    }
    upsertMarker(t, std::string(), default_color_rgb, true);
    return true;
}

const TimelineMarker* Song::findMarkerAtTick(Tick tick) const noexcept {
    const Tick t = std::max<Tick>(0, tick);
    for (const auto& m : markers) {
        if (m.tick == t) {
            return &m;
        }
    }
    return nullptr;
}

const TimelineMarker* Song::findActiveNamedMarkerAtTick(Tick tick) const noexcept {
    const Tick t = std::max<Tick>(0, tick);
    const TimelineMarker* active = nullptr;
    for (const auto& m : markers) {
        if (m.name.empty()) continue;
        if (m.tick <= t) {
            if (!active || m.tick >= active->tick) {
                active = &m;
            }
        }
    }
    return active;
}

std::pair<Tick, Tick> Song::sectionBoundsAtTick(Tick tick) const noexcept {
    const Tick t = std::max<Tick>(0, tick);
    const Tick end_limit = std::max<Tick>(totalLengthTicks(), t + kPPQ * 4);
    Tick lo = 0;
    Tick hi = end_limit;
    for (const auto& m : markers) {
        if (m.tick <= t) {
            lo = std::max(lo, m.tick);
        } else if (m.tick > t) {
            hi = std::min(hi, m.tick);
            break;
        }
    }
    if (hi <= lo) {
        hi = lo + kPPQ * 4;
    }
    return {lo, hi};
}

uint64_t Song::splitClip(uint64_t clip_id, Tick split_tick) {
    TrackClip* c = findClip(clip_id);
    if (!c) {
        return 0;
    }
    const MidiBlock* blk = findBlock(c->block_id);
    const Tick natural_len = (blk && blk->length_ticks > 0) ? blk->length_ticks : 0;
    const Tick eff_len = (c->length_ticks > 0) ? c->length_ticks : natural_len;
    const Tick end_tick = c->start_tick + eff_len;
    if (eff_len <= 1 || split_tick <= c->start_tick || split_tick >= end_tick) {
        return 0;
    }
    const uint8_t track = c->track;
    const uint8_t lane = c->lane;
    const std::string bid = c->block_id;
    const Tick right_len = end_tick - split_tick;
    c->length_ticks = split_tick - c->start_tick;
    return addClip(track, bid, split_tick, right_len, lane);
}

uint8_t Song::addSubLane(uint8_t track) {
    if (track >= kNumChannels) {
        return 0;
    }
    auto& tr = tracks[track];
    if (tr.lane_count < 1) {
        tr.lane_count = 1;
    }
    if (tr.lane_count >= kMaxLanesPerTrack) {
        return 0;
    }
    const uint8_t new_lane = tr.lane_count;
    ++tr.lane_count;
    tr.lane_mute_mask &= static_cast<uint8_t>(~(1u << new_lane));
    return new_lane;
}

bool Song::removeSubLane(uint8_t track, uint8_t lane) {
    if (track >= kNumChannels) {
        return false;
    }
    auto& tr = tracks[track];
    if (lane < 1 || lane >= tr.lane_count) {
        return false;
    }

    clips.erase(
        std::remove_if(clips.begin(), clips.end(),
                       [track, lane](const TrackClip& c) {
                           return c.track == track && c.lane == lane;
                       }),
        clips.end());
    for (auto& c : clips) {
        if (c.track == track && c.lane > lane) {
            --c.lane;
        }
    }

    const uint8_t low_mask = static_cast<uint8_t>((1u << lane) - 1u);
    const uint8_t lower = static_cast<uint8_t>(tr.lane_mute_mask & low_mask);
    const uint8_t upper = static_cast<uint8_t>((tr.lane_mute_mask >> (lane + 1)) << lane);
    tr.lane_mute_mask = static_cast<uint8_t>(lower | upper);
    --tr.lane_count;
    return true;
}

bool Song::isLaneMuted(uint8_t track, uint8_t lane) const noexcept {
    if (track >= kNumChannels || lane == 0 || lane >= kMaxLanesPerTrack) {
        return false;
    }
    return (tracks[track].lane_mute_mask & (1u << lane)) != 0;
}

void Song::setLaneMuted(uint8_t track, uint8_t lane, bool muted) noexcept {
    if (track >= kNumChannels || lane == 0 || lane >= kMaxLanesPerTrack) {
        return;
    }
    const uint8_t bit = static_cast<uint8_t>(1u << lane);
    if (muted) {
        tracks[track].lane_mute_mask |= bit;
    } else {
        tracks[track].lane_mute_mask &= static_cast<uint8_t>(~bit);
    }
}

TrackClip* Song::cloneClipUnique(uint64_t clip_id, const std::string& new_block_id) {
    TrackClip* c = findClip(clip_id);
    if (!c || new_block_id.empty()) {
        return nullptr;
    }
    if (!cloneBlockUnique(c->block_id, new_block_id)) {
        return nullptr;
    }
    c->block_id = new_block_id;
    return c;
}

void Song::syncClipsFromSteps() {
    clips.clear();
    next_clip_id_ = 1;
    Tick step_offset = 0;
    for (const auto& step : steps) {
        const Tick step_len = std::max<Tick>(0, step.length_ticks);
        if (step_len <= 0) {
            continue;
        }
        for (uint8_t ch = 0; ch < kNumChannels; ++ch) {
            const auto& bid = step.block_ids[ch];
            if (!bid.empty() && findBlock(bid) != nullptr) {
                addClip(ch, bid, step_offset, step_len);
            }
        }
        step_offset += step_len;
    }
}

size_t Song::countBlockUsage(const std::string& block_id) const noexcept {
    if (block_id.empty()) {
        return 0;
    }
    size_t count = 0;
    if (!clips.empty()) {
        for (const auto& c : clips) {
            if (c.block_id == block_id) {
                ++count;
            }
        }
    } else {
        for (const auto& step : steps) {
            for (const auto& bid : step.block_ids) {
                if (bid == block_id) {
                    ++count;
                }
            }
        }
    }
    return count;
}

std::vector<std::string> Song::unusedBlockIds() const {
    std::vector<std::string> unused;
    for (const auto& [id, _] : blocks) {
        if (countBlockUsage(id) == 0) {
            unused.push_back(id);
        }
    }
    std::sort(unused.begin(), unused.end());
    return unused;
}

void Song::ensureBlockOrderConsistent() {
    std::vector<std::string> cleaned;
    cleaned.reserve(blocks.size());
    std::unordered_set<std::string> seen;
    seen.reserve(blocks.size() + 4);
    for (const auto& id : block_order) {
        if (blocks.find(id) != blocks.end() && seen.insert(id).second) {
            cleaned.push_back(id);
        }
    }
    std::vector<std::string> missing;
    for (const auto& [id, _] : blocks) {
        if (seen.find(id) == seen.end()) {
            missing.push_back(id);
        }
    }
    std::sort(missing.begin(), missing.end());
    cleaned.insert(cleaned.end(), missing.begin(), missing.end());
    block_order = std::move(cleaned);
}

int Song::displayIdForBlock(const std::string& block_id) const {
    if (block_id.empty() || blocks.find(block_id) == blocks.end()) {
        return 0;
    }
    std::unordered_set<std::string> seen;
    seen.reserve(blocks.size() + 4);
    int disp = 1;
    for (const auto& id : block_order) {
        if (blocks.find(id) != blocks.end() && seen.insert(id).second) {
            if (id == block_id) {
                return disp;
            }
            ++disp;
        }
    }
    std::vector<std::string> missing;
    for (const auto& [id, _] : blocks) {
        if (seen.find(id) == seen.end()) {
            missing.push_back(id);
        }
    }
    std::sort(missing.begin(), missing.end());
    for (size_t i = 0; i < missing.size(); ++i) {
        if (missing[i] == block_id) {
            return disp + static_cast<int>(i);
        }
    }
    return 0;
}

std::string Song::blockIdForDisplayId(int display_id) const {
    if (display_id <= 0) {
        return {};
    }
    const size_t idx = static_cast<size_t>(display_id - 1);
    if (idx < block_order.size() && blocks.find(block_order[idx]) != blocks.end()) {
        return block_order[idx];
    }
    std::vector<std::string> ordered;
    ordered.reserve(blocks.size());
    for (const auto& id : block_order) {
        if (blocks.find(id) != blocks.end() &&
            std::find(ordered.begin(), ordered.end(), id) == ordered.end()) {
            ordered.push_back(id);
        }
    }
    std::vector<std::string> missing;
    for (const auto& [id, _] : blocks) {
        if (std::find(ordered.begin(), ordered.end(), id) == ordered.end()) {
            missing.push_back(id);
        }
    }
    std::sort(missing.begin(), missing.end());
    ordered.insert(ordered.end(), missing.begin(), missing.end());
    return (idx < ordered.size()) ? ordered[idx] : std::string{};
}

bool Song::moveBlockOrder(const std::string& block_id, int delta) {
    if (block_id.empty() || delta == 0) {
        return false;
    }
    ensureBlockOrderConsistent();
    auto it = std::find(block_order.begin(), block_order.end(), block_id);
    if (it == block_order.end()) {
        return false;
    }
    const int cur = static_cast<int>(it - block_order.begin());
    const int max_idx = static_cast<int>(block_order.size()) - 1;
    const int target = std::clamp(cur + delta, 0, max_idx);
    if (target == cur) {
        return false;
    }
    const std::string moved = std::move(block_order[static_cast<size_t>(cur)]);
    block_order.erase(block_order.begin() + cur);
    block_order.insert(block_order.begin() + target, moved);
    return true;
}

bool Song::renameBlock(const std::string& old_id, const std::string& new_id) {
    if (old_id.empty() || new_id.empty() || old_id == new_id) {
        return false;
    }
    auto it = blocks.find(old_id);
    if (it == blocks.end() || blocks.find(new_id) != blocks.end()) {
        return false;
    }

    MidiBlock blk = std::move(it->second);
    blocks.erase(it);
    blk.id = new_id;
    blocks.insert_or_assign(new_id, std::move(blk));

    for (auto& oid : block_order) {
        if (oid == old_id) {
            oid = new_id;
        }
    }
    for (auto& step : steps) {
        for (auto& bid : step.block_ids) {
            if (bid == old_id) {
                bid = new_id;
            }
        }
    }
    for (auto& clip : clips) {
        if (clip.block_id == old_id) {
            clip.block_id = new_id;
        }
    }
    return true;
}

bool Song::deleteBlock(const std::string& block_id) {
    if (block_id.empty()) {
        return false;
    }
    const auto erased = blocks.erase(block_id);
    if (erased == 0) {
        return false;
    }
    block_order.erase(
        std::remove(block_order.begin(), block_order.end(), block_id),
        block_order.end());
    for (auto& step : steps) {
        for (auto& bid : step.block_ids) {
            if (bid == block_id) {
                bid.clear();
            }
        }
    }
    clips.erase(
        std::remove_if(clips.begin(), clips.end(),
                       [&block_id](const TrackClip& c) { return c.block_id == block_id; }),
        clips.end());
    return true;
}

MidiBlock* Song::renderBlockToNew(const std::string& src_id, const std::string& new_id) {
    const MidiBlock* src = findBlock(src_id);
    if (!src || new_id.empty()) {
        return nullptr;
    }
    MidiBlock* created = cloneBlockUnique(src_id, new_id);
    if (!created) {
        return nullptr;
    }
    const ProcessorContext ctx{bpm, 0, root_key, scale};
    created->bakeProcessorsInPlace(ctx);
    created->name = src->name + " (Rendered)";
    return created;
}

std::string Song::generateUniqueBlockId(const std::string& prefix) const {
    const std::string base = prefix.empty() ? "B" : prefix;
    for (int i = 1; i < 100000; ++i) {
        std::string num = std::to_string(i);
        if (num.size() < 2) {
            num.insert(0, 1, '0');
        }
        std::string cand = base + num;
        if (findBlock(cand) == nullptr) {
            return cand;
        }
    }
    size_t suffix = 1;
    while (true) {
        std::string cand = base + "_" + std::to_string(suffix++);
        if (findBlock(cand) == nullptr) {
            return cand;
        }
    }
}

SequenceData Song::compileBlockAuditionSequence(const std::string& block_id, bool looping) const {
    SequenceData seq;
    seq.looping = looping;
    const MidiBlock* block = findBlock(block_id);
    if (!block) {
        return seq;
    }
    const Tick blk_len = std::max<Tick>(kPPQ, block->length_ticks);
    seq.loop_length_ticks = blk_len;

    const ProcessorContext ctx{bpm, 0, root_key, scale};
    const uint8_t out_ch = static_cast<uint8_t>(block->default_channel & 0x0F);

    if (!render_cache_) {
        render_cache_ = std::make_shared<BlockRenderCache>();
    }
    const MidiBlock::RenderFingerprint fp = block->computeRenderFingerprint(root_key, scale);
    std::shared_ptr<const MidiBlock::RenderedBlockData> rendered_ptr;
    {
        std::lock_guard<std::mutex> lock(render_cache_->mutex);
        auto it = render_cache_->entries.find(block->id);
        if (it != render_cache_->entries.end() && it->second.fp == fp && it->second.data) {
            rendered_ptr = it->second.data;
        }
    }
    if (!rendered_ptr) {
        auto fresh = std::make_shared<MidiBlock::RenderedBlockData>(block->renderEffectiveEvents(ctx));
        {
            std::lock_guard<std::mutex> lock(render_cache_->mutex);
            render_cache_->entries[block->id] = {fp, fresh};
        }
        rendered_ptr = std::move(fresh);
    }
    const auto& rendered = *rendered_ptr;

    uint64_t next_id = 1;
    for (const auto& n : rendered.notes) {
        if (n.start_tick < 0 || n.start_tick >= blk_len) {
            continue;
        }
        Tick dur = std::max<Tick>(1, n.duration_tick);
        if (n.start_tick + dur > blk_len) {
            dur = std::max<Tick>(1, blk_len - n.start_tick);
        }
        NoteEvent out_note;
        out_note.id = next_id++;
        out_note.start_tick = n.start_tick;
        out_note.duration_tick = dur;
        out_note.channel = out_ch;
        out_note.pitch = n.pitch;
        out_note.velocity = n.velocity;
        out_note.off_velocity = n.off_velocity;
        seq.notes.push_back(out_note);
    }

    for (const auto& bpc : block->bankProgramEvents()) {
        if (bpc.tick < 0 || bpc.tick >= blk_len) {
            continue;
        }
        if (bpc.bank_msb >= 0) {
            seq.extra_events.push_back(
                {bpc.tick, MidiMessage::cc(out_ch, 0, static_cast<uint8_t>(bpc.bank_msb))});
        }
        if (bpc.bank_lsb >= 0) {
            seq.extra_events.push_back(
                {bpc.tick, MidiMessage::cc(out_ch, 32, static_cast<uint8_t>(bpc.bank_lsb))});
        }
        seq.extra_events.push_back({bpc.tick, MidiMessage::programChange(out_ch, bpc.program)});
    }

    for (const auto& cc : rendered.cc_events) {
        if (cc.tick < 0 || cc.tick >= blk_len) {
            continue;
        }
        seq.extra_events.push_back({cc.tick, MidiMessage::cc(out_ch, cc.cc_number, cc.value)});
    }

    for (const auto& pb : block->pitchBendEvents()) {
        if (pb.tick < 0 || pb.tick >= blk_len) {
            continue;
        }
        seq.extra_events.push_back({pb.tick, MidiMessage::pitchBend(out_ch, pb.value)});
    }

    return seq;
}

void Song::setTempoEvent(Tick tick, double bpm_val) {
    const Tick t = std::max<Tick>(0, tick);
    const double finite_bpm = std::isfinite(bpm_val) ? bpm_val : bpm;
    const double clamped = std::clamp(finite_bpm, 20.0, 400.0);
    const TempoEvent key{t, clamped};
    auto it = std::lower_bound(tempo_events.begin(), tempo_events.end(), key,
                               [](const TempoEvent& a, const TempoEvent& b) {
                                   return a.tick < b.tick;
                               });
    if (it != tempo_events.end() && it->tick == t) {
        it->bpm = clamped;
        auto dup = it + 1;
        while (dup != tempo_events.end() && dup->tick == t) {
            dup = tempo_events.erase(dup);
        }
    } else {
        tempo_events.insert(it, key);
    }
}

void Song::eraseTempoRange(Tick from_tick, Tick to_tick) {
    const Tick lo = std::min(from_tick, to_tick);
    const Tick hi = std::max(from_tick, to_tick);
    tempo_events.erase(
        std::remove_if(tempo_events.begin(), tempo_events.end(),
                       [lo, hi](const TempoEvent& ev) { return ev.tick >= lo && ev.tick <= hi; }),
        tempo_events.end());
}

void Song::thinTempoEvents(double min_delta_bpm) {
    std::stable_sort(tempo_events.begin(), tempo_events.end(),
                     [](const TempoEvent& a, const TempoEvent& b) { return a.tick < b.tick; });
    if (min_delta_bpm <= 0.0 || tempo_events.empty()) {
        return;
    }
    const size_t last_idx = tempo_events.size() - 1;
    bool have_prev = false;
    double prev_val = 120.0;
    std::vector<TempoEvent> kept;
    kept.reserve(tempo_events.size());
    for (size_t i = 0; i < tempo_events.size(); ++i) {
        const auto& ev = tempo_events[i];
        const bool is_last = (i == last_idx);
        const double diff = have_prev ? std::fabs(ev.bpm - prev_val) : min_delta_bpm;
        if (!have_prev || (is_last && std::fabs(ev.bpm - prev_val) > 1e-6) || diff >= min_delta_bpm) {
            kept.push_back(ev);
            prev_val = ev.bpm;
            have_prev = true;
        }
    }
    tempo_events = std::move(kept);
}

double Song::evalTempoSegmentCurve(double u, double tension) noexcept {
    const double cu = std::clamp(u, 0.0, 1.0);
    const double ct = std::isfinite(tension) ? std::clamp(tension, -1.0, 1.0) : 0.0;
    if (std::fabs(ct) < 1e-6) {
        return cu;
    }
    const double p = std::exp(-2.2 * ct);
    return std::clamp(std::pow(cu, p), 0.0, 1.0);
}

size_t Song::upsertTempoNode(const TempoNode& node) {
    TempoNode clean;
    clean.tick = std::max<Tick>(0, node.tick);
    const double base_bpm = std::isfinite(bpm) ? std::clamp(bpm, 20.0, 400.0) : 120.0;
    clean.bpm = std::isfinite(node.bpm) ? std::clamp(node.bpm, 20.0, 400.0) : base_bpm;
    if (std::isfinite(node.out_bpm) && node.out_bpm >= 20.0) {
        clean.out_bpm = std::clamp(node.out_bpm, 20.0, 400.0);
    } else {
        clean.out_bpm = -1.0;
    }
    clean.curve_tension = std::isfinite(node.curve_tension)
                              ? std::clamp(node.curve_tension, -1.0, 1.0)
                              : 0.0;
    clean.step_hold = node.step_hold;

    auto it = std::lower_bound(tempo_nodes.begin(), tempo_nodes.end(), clean,
                               [](const TempoNode& a, const TempoNode& b) {
                                   return a.tick < b.tick;
                               });
    if (it != tempo_nodes.end() && it->tick == clean.tick) {
        *it = clean;
        auto dup = it + 1;
        while (dup != tempo_nodes.end() && dup->tick == clean.tick) {
            dup = tempo_nodes.erase(dup);
        }
        return static_cast<size_t>(std::distance(tempo_nodes.begin(), it));
    }
    it = tempo_nodes.insert(it, clean);
    return static_cast<size_t>(std::distance(tempo_nodes.begin(), it));
}

bool Song::removeTempoNodeAt(size_t index) {
    if (index >= tempo_nodes.size()) {
        return false;
    }
    tempo_nodes.erase(tempo_nodes.begin() + static_cast<ptrdiff_t>(index));
    return true;
}

void Song::promoteLegacyTempoEventsToNodes() {
    if (!tempo_nodes.empty() || tempo_events.empty()) {
        return;
    }
    std::vector<TempoEvent> sorted = tempo_events;
    std::stable_sort(sorted.begin(), sorted.end(),
                     [](const TempoEvent& a, const TempoEvent& b) { return a.tick < b.tick; });
    for (const auto& ev : sorted) {
        upsertTempoNode(TempoNode{ev.tick, ev.bpm, -1.0, 0.0, true});
    }
    tempo_events.clear();
}

double Song::evaluateTempoAtTick(Tick tick) const noexcept {
    const double base = std::isfinite(bpm) ? std::clamp(bpm, 20.0, 400.0) : 120.0;
    if (!tempo_nodes.empty()) {
        if (tick < tempo_nodes.front().tick) {
            return base;
        }
        auto it = std::upper_bound(tempo_nodes.begin(), tempo_nodes.end(), tick,
                                   [](Tick t, const TempoNode& n) { return t < n.tick; });
        const size_t idx = static_cast<size_t>(std::distance(tempo_nodes.begin(), std::prev(it)));
        const TempoNode& cur = tempo_nodes[idx];
        const double start_bpm = (std::isfinite(cur.out_bpm) && cur.out_bpm >= 20.0)
                                     ? std::clamp(cur.out_bpm, 20.0, 400.0)
                                     : (std::isfinite(cur.bpm) ? std::clamp(cur.bpm, 20.0, 400.0) : base);
        if (idx + 1 >= tempo_nodes.size() || cur.step_hold || tick == cur.tick) {
            return start_bpm;
        }
        const TempoNode& nxt = tempo_nodes[idx + 1];
        if (nxt.tick <= cur.tick) {
            return start_bpm;
        }
        const double end_bpm = std::isfinite(nxt.bpm) ? std::clamp(nxt.bpm, 20.0, 400.0) : base;
        const double u = static_cast<double>(tick - cur.tick) /
                         static_cast<double>(nxt.tick - cur.tick);
        const double f = evalTempoSegmentCurve(u, cur.curve_tension);
        return std::clamp(start_bpm + f * (end_bpm - start_bpm), 20.0, 400.0);
    }
    if (tempo_events.empty()) {
        return base;
    }
    auto it = std::upper_bound(tempo_events.begin(), tempo_events.end(), tick,
                               [](Tick t, const TempoEvent& ev) { return t < ev.tick; });
    if (it == tempo_events.begin()) {
        return base;
    }
    const double v = std::prev(it)->bpm;
    return std::isfinite(v) ? std::clamp(v, 20.0, 400.0) : base;
}

std::vector<TempoEvent> Song::compileTempoEvents(Tick sample_step_ticks,
                                                 double min_delta_bpm) const {
    if (tempo_nodes.empty()) {
        return tempo_events;
    }
    const double base = std::isfinite(bpm) ? std::clamp(bpm, 20.0, 400.0) : 120.0;
    const Tick step = std::max<Tick>(1, sample_step_ticks);
    const double safe_delta = std::max(0.0, min_delta_bpm);

    std::vector<TempoNode> sorted = tempo_nodes;
    std::stable_sort(sorted.begin(), sorted.end(),
                     [](const TempoNode& a, const TempoNode& b) { return a.tick < b.tick; });

    std::vector<TempoEvent> out;
    auto pushDedup = [&](Tick t, double b) {
        const Tick ct = std::max<Tick>(0, t);
        const double cb = std::isfinite(b) ? std::clamp(b, 20.0, 400.0) : base;
        if (!out.empty() && out.back().tick == ct) {
            out.back().bpm = cb;
        } else {
            out.push_back({ct, cb});
        }
    };

    if (sorted.front().tick > 0) {
        pushDedup(0, base);
    }

    for (size_t i = 0; i < sorted.size(); ++i) {
        const TempoNode& cur = sorted[i];
        const double start_bpm = (std::isfinite(cur.out_bpm) && cur.out_bpm >= 20.0)
                                     ? std::clamp(cur.out_bpm, 20.0, 400.0)
                                     : (std::isfinite(cur.bpm) ? std::clamp(cur.bpm, 20.0, 400.0) : base);
        pushDedup(cur.tick, start_bpm);

        if (i + 1 >= sorted.size()) {
            break;
        }
        const TempoNode& nxt = sorted[i + 1];
        if (cur.step_hold || nxt.tick <= cur.tick) {
            continue;
        }
        const double end_bpm = std::isfinite(nxt.bpm) ? std::clamp(nxt.bpm, 20.0, 400.0) : base;
        if (std::fabs(end_bpm - start_bpm) < 0.05) {
            continue;
        }
        double last_emitted = start_bpm;
        for (Tick t = cur.tick + step; t < nxt.tick; t += step) {
            const double u = static_cast<double>(t - cur.tick) /
                             static_cast<double>(nxt.tick - cur.tick);
            const double v = std::clamp(
                start_bpm + evalTempoSegmentCurve(u, cur.curve_tension) * (end_bpm - start_bpm),
                20.0, 400.0);
            if (safe_delta <= 0.0 || std::fabs(v - last_emitted) >= safe_delta) {
                pushDedup(t, v);
                last_emitted = v;
            }
        }
    }
    return out;
}

double Song::effectiveBpmAtTick(Tick tick) const noexcept {
    return evaluateTempoAtTick(tick);
}

void Song::setGlobalVolumeEvent(Tick tick, uint8_t percent) {
    const Tick t = std::max<Tick>(0, tick);
    const uint8_t pct = static_cast<uint8_t>(std::min<int>(percent, 100));
    const GlobalVolumeEvent key{t, pct};
    auto it = std::lower_bound(global_volume_events.begin(), global_volume_events.end(), key,
                               [](const GlobalVolumeEvent& a, const GlobalVolumeEvent& b) {
                                   return a.tick < b.tick;
                               });
    if (it != global_volume_events.end() && it->tick == t) {
        it->percent = pct;
        auto dup = it + 1;
        while (dup != global_volume_events.end() && dup->tick == t) {
            dup = global_volume_events.erase(dup);
        }
    } else {
        global_volume_events.insert(it, key);
    }
}

void Song::eraseGlobalVolumeRange(Tick from_tick, Tick to_tick) {
    const Tick lo = std::min(from_tick, to_tick);
    const Tick hi = std::max(from_tick, to_tick);
    global_volume_events.erase(
        std::remove_if(global_volume_events.begin(), global_volume_events.end(),
                       [lo, hi](const GlobalVolumeEvent& ev) { return ev.tick >= lo && ev.tick <= hi; }),
        global_volume_events.end());
}

void Song::thinGlobalVolumeEvents(int min_delta_pct) {
    std::stable_sort(global_volume_events.begin(), global_volume_events.end(),
                     [](const GlobalVolumeEvent& a, const GlobalVolumeEvent& b) {
                         return a.tick < b.tick;
                     });
    if (min_delta_pct <= 0 || global_volume_events.empty()) {
        return;
    }
    const size_t last_idx = global_volume_events.size() - 1;
    bool have_prev = false;
    int prev_val = 100;
    std::vector<GlobalVolumeEvent> kept;
    kept.reserve(global_volume_events.size());
    for (size_t i = 0; i < global_volume_events.size(); ++i) {
        const auto& ev = global_volume_events[i];
        const bool is_last = (i == last_idx);
        const int diff = have_prev ? std::abs(static_cast<int>(ev.percent) - prev_val) : min_delta_pct;
        if (!have_prev || (is_last && ev.percent != prev_val) || diff >= min_delta_pct) {
            kept.push_back(ev);
            prev_val = ev.percent;
            have_prev = true;
        }
    }
    global_volume_events = std::move(kept);
}

uint8_t Song::globalVolumePercentAtTick(Tick tick) const noexcept {
    if (global_volume_events.empty()) {
        return 100;
    }
    auto it = std::upper_bound(global_volume_events.begin(), global_volume_events.end(), tick,
                               [](Tick t, const GlobalVolumeEvent& ev) { return t < ev.tick; });
    if (it == global_volume_events.begin()) {
        return 100;
    }
    return static_cast<uint8_t>(std::min<int>(std::prev(it)->percent, 100));
}

std::array<int8_t, kNumChannels> Song::extractStartupSysExVolumes() const noexcept {
    std::array<int8_t, kNumChannels> vols{};
    vols.fill(-1);
    for (const auto& pkt : startupSysEx()) {
        // Yamaha XG Multi-Part Parameter Change: F0 43 1n 4C 08 <ch:0..15> <al> <dd...> F7
        if (pkt.size() >= 9 &&
            pkt[0] == 0xF0 && pkt[1] == 0x43 &&
            (pkt[2] & 0xF0) == 0x10 && pkt[3] == 0x4C &&
            pkt[4] == 0x08 && pkt[5] < kNumChannels &&
            pkt.back() == 0xF7) {
            const uint8_t ch = pkt[5];
            const uint8_t al = pkt[6];
            if (al <= 0x0B) {
                const size_t data_idx = 7 + static_cast<size_t>(0x0B - al);
                if (data_idx + 1 < pkt.size()) {
                    vols[ch] = static_cast<int8_t>(pkt[data_idx] & 0x7F);
                }
            }
        }
    }
    return vols;
}

uint8_t Song::resolveCc7BaseVolume(uint8_t ch,
                                   const std::array<int8_t, kNumChannels>& syx_vols) const noexcept {
    const size_t idx = std::min<size_t>(ch, kNumChannels - 1);
    if (tracks[idx].initial_volume >= 0) {
        return static_cast<uint8_t>(std::clamp<int>(tracks[idx].initial_volume, 0, 127));
    }
    if (syx_vols[idx] >= 0) {
        return static_cast<uint8_t>(std::clamp<int>(syx_vols[idx], 0, 127));
    }
    return 100;  // GM/XG default fallback
}

SequenceData Song::compileToSequence(bool looping) const {
    const auto t0 = std::chrono::steady_clock::now();
    if (!render_cache_) {
        render_cache_ = std::make_shared<BlockRenderCache>();
    }

    SequenceData seq;
    seq.looping = looping;
    seq.loop_length_ticks = totalLengthTicks();
    seq.tempo_events = compileTempoEvents();

    // Pass 1: Collect unique active blocks referenced by unmuted clips or legacy steps.
    std::vector<const MidiBlock*> active_blocks;
    std::unordered_set<std::string> seen_ids;
    auto collectBlock = [&](const MidiBlock* b) {
        if (!b) return;
        if (seen_ids.insert(b->id).second) {
            active_blocks.push_back(b);
        }
    };
    if (!clips.empty()) {
        for (const auto& clip : clips) {
            if (isLaneMuted(clip.track, clip.lane)) {
                continue;
            }
            collectBlock(findBlock(clip.block_id));
        }
    } else {
        for (const auto& step : steps) {
            if (step.length_ticks <= 0) {
                continue;
            }
            for (uint8_t ch = 0; ch < kNumChannels; ++ch) {
                if (!step.block_ids[ch].empty()) {
                    collectBlock(findBlock(step.block_ids[ch]));
                }
            }
        }
    }

    struct MissItem {
        const MidiBlock* block = nullptr;
        MidiBlock::RenderFingerprint fp{};
    };
    std::unordered_map<std::string, std::shared_ptr<const MidiBlock::RenderedBlockData>> local_rendered;
    local_rendered.reserve(active_blocks.size() + 4);
    std::vector<MissItem> misses;
    size_t cache_hits = 0;
    size_t heavy_misses = 0;

    {
        std::lock_guard<std::mutex> lock(render_cache_->mutex);
        for (const MidiBlock* b : active_blocks) {
            const auto fp = b->computeRenderFingerprint(root_key, scale);
            auto it = render_cache_->entries.find(b->id);
            if (it != render_cache_->entries.end() && it->second.fp == fp && it->second.data) {
                local_rendered.emplace(b->id, it->second.data);
                ++cache_hits;
            } else {
                misses.push_back({b, fp});
                if (!b->processors().empty()) {
                    ++heavy_misses;
                }
            }
        }
    }

    // Pass 2: Render cache misses (conditionally in parallel via reusable worker pool when >= 4 FX blocks miss).
    std::vector<std::shared_ptr<const MidiBlock::RenderedBlockData>> miss_results(misses.size());
    bool used_parallel = false;
    size_t worker_threads = 1;
    if (!misses.empty()) {
        const ProcessorContext ctx{bpm, 0, root_key, scale};
        constexpr size_t kParallelThreshold = 4;
        auto& pool = BlockRenderWorkerPool::instance();
        if (heavy_misses >= kParallelThreshold && pool.workerCount() >= 2) {
            used_parallel = true;
            worker_threads = pool.workerCount();
            pool.parallelFor(misses.size(), [&](size_t idx) {
                miss_results[idx] = std::make_shared<MidiBlock::RenderedBlockData>(
                    misses[idx].block->renderEffectiveEvents(ctx));
            });
        } else {
            for (size_t idx = 0; idx < misses.size(); ++idx) {
                miss_results[idx] = std::make_shared<MidiBlock::RenderedBlockData>(
                    misses[idx].block->renderEffectiveEvents(ctx));
            }
        }

        // Pass 3: Publish newly rendered entries back into the shared cache & prune excessive stale keys.
        std::lock_guard<std::mutex> lock(render_cache_->mutex);
        for (size_t idx = 0; idx < misses.size(); ++idx) {
            const std::string& bid = misses[idx].block->id;
            render_cache_->entries[bid] = {misses[idx].fp, miss_results[idx]};
            local_rendered.emplace(bid, std::move(miss_results[idx]));
        }
        const size_t max_entries = blocks.size() * 2 + 64;
        if (render_cache_->entries.size() > max_entries) {
            for (auto it = render_cache_->entries.begin(); it != render_cache_->entries.end();) {
                if (blocks.find(it->first) == blocks.end()) {
                    it = render_cache_->entries.erase(it);
                } else {
                    ++it;
                }
            }
        }
    }

    // Pass 4: Assemble flat SequenceData sequentially in exact original clip/step order.
    uint64_t next_id = 1;
    std::array<bool, kNumChannels> active_ch{};

    auto emitTiledBlock = [&](const MidiBlock& block,
                              uint8_t track_idx,
                              Tick start_offset,
                              Tick span_len) {
        if (span_len <= 0) {
            return;
        }
        const auto& tr = tracks[std::min<size_t>(track_idx, kNumChannels - 1)];
        const uint8_t out_ch = static_cast<uint8_t>(tr.channel & 0x0F);
        active_ch[out_ch] = true;
        const Tick blk_len = (block.length_ticks > 0) ? block.length_ticks : span_len;

        auto cache_it = local_rendered.find(block.id);
        if (cache_it == local_rendered.end() || !cache_it->second) {
            return;
        }
        const auto& rendered = *cache_it->second;

        for (Tick tile = 0; tile < span_len; tile += blk_len) {
            const Tick remaining = span_len - tile;
            const Tick tile_limit = std::min(blk_len, remaining);
            for (const auto& n : rendered.notes) {
                if (n.start_tick < 0 || n.start_tick >= tile_limit) {
                    continue;
                }
                Tick dur = std::max<Tick>(1, n.duration_tick);
                if (n.start_tick + dur > tile_limit) {
                    dur = std::max<Tick>(1, tile_limit - n.start_tick);
                }
                const int shifted_pitch =
                    (out_ch == 9) ? static_cast<int>(n.pitch)
                                  : std::clamp(static_cast<int>(n.pitch) + static_cast<int>(tr.transpose), 0, 127);

                NoteEvent out_note;
                out_note.id = next_id++;
                out_note.start_tick = start_offset + tile + n.start_tick;
                out_note.duration_tick = dur;
                out_note.channel = out_ch;
                out_note.pitch = static_cast<uint8_t>(shifted_pitch);
                out_note.velocity = n.velocity;
                out_note.off_velocity = n.off_velocity;
                seq.notes.push_back(out_note);
            }

            for (const auto& bpc : block.bankProgramEvents()) {
                if (bpc.tick < 0 || bpc.tick >= tile_limit) {
                    continue;
                }
                const Tick abs_t = start_offset + tile + bpc.tick;
                if (bpc.bank_msb >= 0) {
                    seq.extra_events.push_back(
                        {abs_t, MidiMessage::cc(out_ch, 0, static_cast<uint8_t>(bpc.bank_msb))});
                }
                if (bpc.bank_lsb >= 0) {
                    seq.extra_events.push_back(
                        {abs_t, MidiMessage::cc(out_ch, 32, static_cast<uint8_t>(bpc.bank_lsb))});
                }
                seq.extra_events.push_back({abs_t, MidiMessage::programChange(out_ch, bpc.program)});
            }

            for (const auto& cc : rendered.cc_events) {
                if (cc.tick < 0 || cc.tick >= tile_limit) {
                    continue;
                }
                seq.extra_events.push_back({start_offset + tile + cc.tick,
                                            MidiMessage::cc(out_ch, cc.cc_number, cc.value)});
            }

            for (const auto& pb : block.pitchBendEvents()) {
                if (pb.tick < 0 || pb.tick >= tile_limit) {
                    continue;
                }
                seq.extra_events.push_back({start_offset + tile + pb.tick,
                                            MidiMessage::pitchBend(out_ch, pb.value)});
            }
        }
    };

    if (!clips.empty()) {
        for (const auto& clip : clips) {
            if (isLaneMuted(clip.track, clip.lane)) {
                continue;
            }
            const MidiBlock* block = findBlock(clip.block_id);
            if (!block) {
                continue;
            }
            const Tick span_len = (clip.length_ticks > 0) ? clip.length_ticks : block->length_ticks;
            emitTiledBlock(*block, clip.track, std::max<Tick>(0, clip.start_tick), span_len);
        }
    } else {
        Tick step_offset = 0;
        for (const auto& step : steps) {
            const Tick step_len = std::max<Tick>(0, step.length_ticks);
            if (step_len <= 0) {
                continue;
            }
            for (uint8_t ch = 0; ch < kNumChannels; ++ch) {
                const auto& bid = step.block_ids[ch];
                if (bid.empty()) {
                    continue;
                }
                const MidiBlock* block = findBlock(bid);
                if (!block) {
                    continue;
                }
                emitTiledBlock(*block, ch, step_offset, step_len);
            }
            step_offset += step_len;
        }
    }

    // Emit explicit initial Pan (CC10) & Volume (CC7) at tick 0 (Strategy V1: skip when -1)
    for (uint8_t ch = 0; ch < kNumChannels; ++ch) {
        const auto& tr = tracks[ch];
        const uint8_t out_ch = static_cast<uint8_t>(tr.channel & 0x0F);
        if (tr.initial_pan >= 0) {
            active_ch[out_ch] = true;
            seq.extra_events.push_back(
                {0, MidiMessage::cc(out_ch, 10, static_cast<uint8_t>(std::clamp<int>(tr.initial_pan, 0, 127)))});
        }
        if (tr.initial_volume >= 0) {
            active_ch[out_ch] = true;
            seq.extra_events.push_back(
                {0, MidiMessage::cc(out_ch, 7, static_cast<uint8_t>(std::clamp<int>(tr.initial_volume, 0, 127)))});
        }
    }

    // Two-pointer merge scaling per-channel base CC11 or CC7 by global_volume_events (%)
    if (!global_volume_events.empty()) {
        const uint8_t target_cc =
            (global_volume_mode == GlobalVolumeMode::CC11Expression) ? uint8_t{11} : uint8_t{7};

        std::vector<ScheduledEvent> other_extra;
        std::vector<ScheduledEvent> raw_target;
        other_extra.reserve(seq.extra_events.size());
        for (const auto& ev : seq.extra_events) {
            if (ev.msg.type == MidiEventType::ControlChange && ev.msg.data1 == target_cc) {
                raw_target.push_back(ev);
            } else {
                other_extra.push_back(ev);
            }
        }
        std::stable_sort(raw_target.begin(), raw_target.end(),
                         [](const ScheduledEvent& a, const ScheduledEvent& b) {
                             if (a.tick != b.tick) return a.tick < b.tick;
                             return a.msg.channel < b.msg.channel;
                         });

        std::vector<GlobalVolumeEvent> gv = global_volume_events;
        std::stable_sort(gv.begin(), gv.end(),
                         [](const GlobalVolumeEvent& a, const GlobalVolumeEvent& b) {
                             return a.tick < b.tick;
                         });
        // Deduplicate same-tick global volume events keeping last
        if (gv.size() > 1) {
            size_t w = 0;
            for (size_t i = 0; i < gv.size(); ++i) {
                if (w > 0 && gv[w - 1].tick == gv[i].tick) {
                    gv[w - 1].percent = gv[i].percent;
                } else {
                    gv[w++] = gv[i];
                }
            }
            gv.resize(w);
        }

        const auto syx_vols = extractStartupSysExVolumes();
        std::array<int, kNumChannels> base{};
        std::array<int, kNumChannels> last_sent{};
        last_sent.fill(-1);
        for (uint8_t ch = 0; ch < kNumChannels; ++ch) {
            base[ch] = (target_cc == 11) ? 127 : static_cast<int>(resolveCc7BaseVolume(ch, syx_vols));
        }
        uint8_t cur_pct = 100;

        size_t ri = 0;
        size_t gi = 0;
        while (ri < raw_target.size() || gi < gv.size()) {
            Tick t = 0;
            if (ri < raw_target.size() && gi < gv.size()) {
                t = std::min(raw_target[ri].tick, gv[gi].tick);
            } else if (ri < raw_target.size()) {
                t = raw_target[ri].tick;
            } else {
                t = gv[gi].tick;
            }

            std::array<bool, kNumChannels> raw_touched{};
            while (ri < raw_target.size() && raw_target[ri].tick == t) {
                const uint8_t ch = static_cast<uint8_t>(raw_target[ri].msg.channel & 0x0F);
                base[ch] = static_cast<int>(raw_target[ri].msg.data2 & 0x7F);
                active_ch[ch] = true;
                raw_touched[ch] = true;
                ++ri;
            }

            bool gv_hit = false;
            while (gi < gv.size() && gv[gi].tick == t) {
                cur_pct = static_cast<uint8_t>(std::min<int>(gv[gi].percent, 100));
                gv_hit = true;
                ++gi;
            }

            for (uint8_t ch = 0; ch < kNumChannels; ++ch) {
                if (raw_touched[ch] || (gv_hit && active_ch[ch])) {
                    const int eff = std::clamp(
                        static_cast<int>(std::llround(static_cast<double>(base[ch]) *
                                                      static_cast<double>(cur_pct) / 100.0)),
                        0, 127);
                    if (eff != last_sent[ch]) {
                        other_extra.push_back({t, MidiMessage::cc(ch, target_cc, static_cast<uint8_t>(eff))});
                        last_sent[ch] = eff;
                    }
                }
            }
        }
        seq.extra_events = std::move(other_extra);
    }

    const auto t1 = std::chrono::steady_clock::now();
    const int64_t elapsed_us = std::chrono::duration_cast<std::chrono::microseconds>(t1 - t0).count();
    {
        std::lock_guard<std::mutex> lock(render_cache_->mutex);
        auto& st = render_cache_->stats;
        st.last_unique_blocks = active_blocks.size();
        st.last_cache_hits = cache_hits;
        st.last_cache_misses = misses.size();
        st.last_parallel_used = used_parallel;
        st.last_worker_threads = worker_threads;
        st.last_compile_us = elapsed_us;
        st.total_compiles += 1;
        st.total_cache_hits += cache_hits;
        st.total_cache_misses += misses.size();
    }

    return seq;
}

}  // namespace midiseq
