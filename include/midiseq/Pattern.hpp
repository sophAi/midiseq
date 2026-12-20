#pragma once

#include "midiseq/Types.hpp"

#include <algorithm>
#include <vector>

namespace midiseq {

struct SequenceData {
    Tick loop_length_ticks = 0;
    bool looping = true;
    std::vector<NoteEvent> notes;
    std::vector<ScheduledEvent> extra_events;  // Program Change, CC, Pitch Bend, etc.
};

// Immutable flat playback snapshot consumed by the RT SequencerEngine without locking.
struct CompiledPlaybackBuffer {
    Tick length_ticks = 0;
    bool looping = true;
    std::vector<ScheduledEvent> events;

    static CompiledPlaybackBuffer compile(const SequenceData& seq) {
        CompiledPlaybackBuffer out;
        out.length_ticks = seq.loop_length_ticks;
        out.looping = seq.looping;
        out.events.reserve(seq.notes.size() * 2 + seq.extra_events.size());

        const bool has_bound = (seq.loop_length_ticks > 0);

        for (const auto& note : seq.notes) {
            if (note.velocity == 0) {
                continue;
            }

            Tick start = note.start_tick;
            if (start < 0) {
                continue;
            }
            if (has_bound && start >= seq.loop_length_ticks) {
                continue;
            }

            Tick duration = std::max<Tick>(1, note.duration_tick);
            Tick end = start + duration;

            if (has_bound && seq.looping) {
                if (start >= seq.loop_length_ticks - 1) {
                    start = std::max<Tick>(0, seq.loop_length_ticks - 2);
                }
                if (end >= seq.loop_length_ticks) {
                    end = seq.loop_length_ticks - 1;
                }
                if (end <= start) {
                    end = start + 1;
                }
            }

            out.events.push_back({start, MidiMessage::noteOn(note.channel, note.pitch, note.velocity)});
            out.events.push_back({end, MidiMessage::noteOff(note.channel, note.pitch, note.off_velocity)});
        }

        for (const auto& ev : seq.extra_events) {
            if (ev.tick < 0) {
                continue;
            }
            if (has_bound && ev.tick >= seq.loop_length_ticks) {
                continue;
            }
            out.events.push_back(ev);
        }

        std::stable_sort(out.events.begin(), out.events.end(),
                         [](const ScheduledEvent& a, const ScheduledEvent& b) {
                             if (a.tick != b.tick) {
                                 return a.tick < b.tick;
                             }
                             return eventOrderPriority(a.msg.type) < eventOrderPriority(b.msg.type);
                         });

        return out;
    }
};

}  // namespace midiseq
