#include "midiseq/Song.hpp"

#include <algorithm>
#include <array>

namespace midiseq {

Song::Song() {
    for (uint8_t ch = 0; ch < kNumChannels; ++ch) {
        tracks[ch].channel = ch;
        tracks[ch].name = (ch == 9) ? "GM Drums" : ("Track " + std::to_string(ch + 1));
    }
}

MidiBlock& Song::createBlock(const std::string& id,
                             const std::string& name,
                             uint8_t default_channel,
                             Tick length_ticks,
                             int lpb) {
    MidiBlock block(id, name.empty() ? id : name, default_channel, length_ticks, lpb);
    auto [it, inserted] = blocks.insert_or_assign(id, std::move(block));
    (void)inserted;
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
    Tick total = 0;
    for (const auto& step : steps) {
        total += std::max<Tick>(0, step.length_ticks);
    }
    return total;
}

SequenceData Song::compileToSequence(bool looping) const {
    SequenceData seq;
    seq.looping = looping;
    seq.loop_length_ticks = totalLengthTicks();

    // Note: midiseq intentionally does NOT emit unsolicited ProgramChange / CC 7 / CC 10
    // at tick 0 so external synths (e.g. syxg100-standalone) keep full control of voices & mix.
    uint64_t next_id = 1;
    Tick step_offset = 0;

    for (const auto& step : steps) {
        const Tick step_len = std::max<Tick>(0, step.length_ticks);
        if (step_len <= 0) {
            continue;
        }

        ProcessorContext ctx;
        ctx.bpm = bpm;
        ctx.current_tick = step_offset;
        ctx.root_key = root_key;
        ctx.scale = scale;

        for (uint8_t ch = 0; ch < kNumChannels; ++ch) {
            const auto& bid = step.block_ids[ch];
            if (bid.empty()) {
                continue;
            }
            const MidiBlock* block = findBlock(bid);
            if (!block) {
                continue;
            }
            const auto& tr = tracks[ch];
            const uint8_t out_ch = static_cast<uint8_t>(tr.channel & 0x0F);
            const Tick blk_len = (block->length_ticks > 0) ? block->length_ticks : step_len;

            const auto rendered = block->renderEffectiveNotes(ctx);

            for (Tick tile = 0; tile < step_len; tile += blk_len) {
                const Tick remaining = step_len - tile;
                for (const auto& n : rendered) {
                    if (n.start_tick < 0 || n.start_tick >= remaining) {
                        continue;
                    }
                    Tick dur = std::max<Tick>(1, n.duration_tick);
                    if (n.start_tick + dur > remaining) {
                        dur = std::max<Tick>(1, remaining - n.start_tick);
                    }
                    const int shifted_pitch =
                        (out_ch == 9) ? static_cast<int>(n.pitch)
                                      : std::clamp(static_cast<int>(n.pitch) + static_cast<int>(tr.transpose), 0, 127);

                    NoteEvent out_note;
                    out_note.id = next_id++;
                    out_note.start_tick = step_offset + tile + n.start_tick;
                    out_note.duration_tick = dur;
                    out_note.channel = out_ch;
                    out_note.pitch = static_cast<uint8_t>(shifted_pitch);
                    out_note.velocity = n.velocity;
                    out_note.off_velocity = n.off_velocity;
                    seq.notes.push_back(out_note);
                }

                for (const auto& cc : block->ccEvents()) {
                    if (cc.tick < 0 || cc.tick >= remaining) {
                        continue;
                    }
                    seq.extra_events.push_back({step_offset + tile + cc.tick,
                                                MidiMessage::cc(out_ch, cc.cc_number, cc.value)});
                }
            }
        }

        step_offset += step_len;
    }

    return seq;
}

}  // namespace midiseq
