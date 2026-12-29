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
    std::vector<TempoEvent> tempo_events;      // Global tempo map (empty => use engine base BPM)
};

// Immutable flat playback snapshot consumed by the RT SequencerEngine without locking.
struct CompiledPlaybackBuffer {
    Tick length_ticks = 0;
    bool looping = true;
    std::vector<ScheduledEvent> events;
    std::vector<TempoEvent> tempo_events;

    double bpmAtTick(Tick tick, double fallback_bpm) const noexcept {
        if (tempo_events.empty()) {
            return fallback_bpm;
        }
        auto it = std::upper_bound(tempo_events.begin(), tempo_events.end(), tick,
                                   [](Tick t, const TempoEvent& ev) { return t < ev.tick; });
        if (it == tempo_events.begin()) {
            return fallback_bpm;
        }
        return std::prev(it)->bpm;
    }

    static CompiledPlaybackBuffer compile(const SequenceData& seq) {
        CompiledPlaybackBuffer out;
        out.length_ticks = seq.loop_length_ticks;
        out.looping = seq.looping;
        out.events.reserve(seq.notes.size() * 2 + seq.extra_events.size());

        struct NoteSpan {
            Tick start = 0;
            Tick end = 0;
            uint8_t channel = 0;
            uint8_t pitch = 0;
            uint8_t velocity = 0;
            uint8_t off_velocity = 0;
        };

        std::vector<NoteSpan> spans;
        spans.reserve(seq.notes.size());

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
                if (seq.loop_length_ticks < 2) {
                    continue;
                }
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

            spans.push_back({start, end,
                             static_cast<uint8_t>(note.channel & 0x0F),
                             static_cast<uint8_t>(note.pitch & 0x7F),
                             note.velocity,
                             note.off_velocity});
        }

        // Normalize overlapping and duplicate-start same-pitch notes per (channel, pitch)
        // so emitted MIDI streams strictly alternate NoteOn -> NoteOff without early cutoffs.
        std::stable_sort(spans.begin(), spans.end(),
                         [](const NoteSpan& a, const NoteSpan& b) {
                             if (a.channel != b.channel) return a.channel < b.channel;
                             if (a.pitch != b.pitch) return a.pitch < b.pitch;
                             if (a.start != b.start) return a.start < b.start;
                             return a.end < b.end;
                         });

        bool has_active = false;
        uint8_t active_ch = 0;
        uint8_t active_pitch = 0;
        Tick active_start = 0;
        Tick active_end = 0;
        uint8_t active_off_vel = 0;
        size_t last_on_index = 0;

        for (const auto& s : spans) {
            if (has_active && (s.channel != active_ch || s.pitch != active_pitch)) {
                out.events.push_back({active_end, MidiMessage::noteOff(active_ch, active_pitch, active_off_vel)});
                has_active = false;
            }

            if (!has_active) {
                last_on_index = out.events.size();
                out.events.push_back({s.start, MidiMessage::noteOn(s.channel, s.pitch, s.velocity)});
                active_ch = s.channel;
                active_pitch = s.pitch;
                active_start = s.start;
                active_end = s.end;
                active_off_vel = s.off_velocity;
                has_active = true;
            } else if (s.start == active_start) {
                // Exact duplicate start tick on same (ch, pitch): merge keeping max velocity & longest end.
                out.events[last_on_index].msg.data2 = std::max(out.events[last_on_index].msg.data2, s.velocity);
                if (s.end >= active_end) {
                    active_end = s.end;
                    active_off_vel = s.off_velocity;
                }
            } else if (s.start < active_end) {
                // Overlapping same-pitch note: close previous voice at re-trigger tick before new NoteOn.
                out.events.push_back({s.start, MidiMessage::noteOff(s.channel, s.pitch, active_off_vel)});
                last_on_index = out.events.size();
                out.events.push_back({s.start, MidiMessage::noteOn(s.channel, s.pitch, s.velocity)});
                active_start = s.start;
                if (s.end >= active_end) {
                    active_end = s.end;
                    active_off_vel = s.off_velocity;
                }
            } else {
                // Non-overlapping or back-to-back.
                out.events.push_back({active_end, MidiMessage::noteOff(active_ch, active_pitch, active_off_vel)});
                last_on_index = out.events.size();
                out.events.push_back({s.start, MidiMessage::noteOn(s.channel, s.pitch, s.velocity)});
                active_start = s.start;
                active_end = s.end;
                active_off_vel = s.off_velocity;
            }
        }
        if (has_active) {
            out.events.push_back({active_end, MidiMessage::noteOff(active_ch, active_pitch, active_off_vel)});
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
                             return eventOrderPriority(a.msg) < eventOrderPriority(b.msg);
                         });

        out.tempo_events.reserve(seq.tempo_events.size());
        for (const auto& te : seq.tempo_events) {
            if (te.tick < 0 || !std::isfinite(te.bpm)) {
                continue;
            }
            out.tempo_events.push_back({te.tick, std::clamp(te.bpm, 20.0, 400.0)});
        }
        std::stable_sort(out.tempo_events.begin(), out.tempo_events.end(),
                         [](const TempoEvent& a, const TempoEvent& b) { return a.tick < b.tick; });
        if (out.tempo_events.size() > 1) {
            size_t w = 0;
            for (size_t i = 0; i < out.tempo_events.size(); ++i) {
                if (w > 0 && out.tempo_events[w - 1].tick == out.tempo_events[i].tick) {
                    out.tempo_events[w - 1].bpm = out.tempo_events[i].bpm;
                } else {
                    out.tempo_events[w++] = out.tempo_events[i];
                }
            }
            out.tempo_events.resize(w);
        }

        return out;
    }
};

}  // namespace midiseq
