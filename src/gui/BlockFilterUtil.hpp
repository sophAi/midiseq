#pragma once

#include "midiseq/MidiBlock.hpp"
#include "midiseq/Song.hpp"

#include <QRegularExpression>
#include <QSet>
#include <QString>
#include <QStringList>

#include <algorithm>
#include <array>
#include <string>
#include <vector>

namespace midiseq::gui {

// Standard General MIDI Level 1 patch names (0..127).
inline constexpr std::array<const char*, 128> kGmProgramNames = {
    // 0-7: Piano
    "Acoustic Grand Piano",
    "Bright Acoustic Piano",
    "Electric Grand Piano",
    "Honky-tonk Piano",
    "Electric Piano 1",
    "Electric Piano 2",
    "Harpsichord",
    "Clavi",
    // 8-15: Chromatic Percussion
    "Celesta",
    "Glockenspiel",
    "Music Box",
    "Vibraphone",
    "Marimba",
    "Xylophone",
    "Tubular Bells",
    "Dulcimer",
    // 16-23: Organ
    "Drawbar Organ",
    "Percussive Organ",
    "Rock Organ",
    "Church Organ",
    "Reed Organ",
    "Accordion",
    "Harmonica",
    "Tango Accordion",
    // 24-31: Guitar
    "Acoustic Guitar (nylon)",
    "Acoustic Guitar (steel)",
    "Electric Guitar (jazz)",
    "Electric Guitar (clean)",
    "Electric Guitar (muted)",
    "Overdriven Guitar",
    "Distortion Guitar",
    "Guitar Harmonics",
    // 32-39: Bass
    "Acoustic Bass",
    "Electric Bass (finger)",
    "Electric Bass (pick)",
    "Fretless Bass",
    "Slap Bass 1",
    "Slap Bass 2",
    "Synth Bass 1",
    "Synth Bass 2",
    // 40-47: Strings
    "Violin",
    "Viola",
    "Cello",
    "Contrabass",
    "Tremolo Strings",
    "Pizzicato Strings",
    "Orchestral Harp",
    "Timpani",
    // 48-55: Ensemble
    "String Ensemble 1",
    "String Ensemble 2",
    "SynthStrings 1",
    "SynthStrings 2",
    "Choir Aahs",
    "Voice Oohs",
    "Synth Voice",
    "Orchestra Hit",
    // 56-63: Brass
    "Trumpet",
    "Trombone",
    "Tuba",
    "Muted Trumpet",
    "French Horn",
    "Brass Section",
    "SynthBrass 1",
    "SynthBrass 2",
    // 64-71: Reed
    "Soprano Sax",
    "Alto Sax",
    "Tenor Sax",
    "Baritone Sax",
    "Oboe",
    "English Horn",
    "Bassoon",
    "Clarinet",
    // 72-79: Pipe
    "Piccolo",
    "Flute",
    "Recorder",
    "Pan Flute",
    "Blown Bottle",
    "Shakuhachi",
    "Whistle",
    "Ocarina",
    // 80-87: Synth Lead
    "Lead 1 (square)",
    "Lead 2 (sawtooth)",
    "Lead 3 (calliope)",
    "Lead 4 (chiff)",
    "Lead 5 (charang)",
    "Lead 6 (voice)",
    "Lead 7 (fifths)",
    "Lead 8 (bass + lead)",
    // 88-95: Synth Pad
    "Pad 1 (new age)",
    "Pad 2 (warm)",
    "Pad 3 (polysynth)",
    "Pad 4 (choir)",
    "Pad 5 (bowed)",
    "Pad 6 (metallic)",
    "Pad 7 (halo)",
    "Pad 8 (sweep)",
    // 96-103: Synth Effects
    "FX 1 (rain)",
    "FX 2 (soundtrack)",
    "FX 3 (crystal)",
    "FX 4 (atmosphere)",
    "FX 5 (brightness)",
    "FX 6 (goblins)",
    "FX 7 (echoes)",
    "FX 8 (sci-fi)",
    // 104-111: Ethnic
    "Sitar",
    "Banjo",
    "Shamisen",
    "Koto",
    "Kalimba",
    "Bagpipe",
    "Fiddle",
    "Shanai",
    // 112-119: Percussive
    "Tinkle Bell",
    "Agogo",
    "Steel Drums",
    "Woodblock",
    "Taiko Drum",
    "Melodic Tom",
    "Synth Drum",
    "Reverse Cymbal",
    // 120-127: Sound Effects
    "Guitar Fret Noise",
    "Breath Noise",
    "Seashore",
    "Bird Tweet",
    "Telephone Ring",
    "Helicopter",
    "Applause",
    "Gunshot",
};

inline std::vector<std::string> parseTagsString(const QString& text) {
    static const QRegularExpression kSep(QStringLiteral(R"([,\x{FF0C}]+)"));
    std::vector<std::string> result;
    QSet<QString> seen_lower;
    const QStringList parts = text.split(kSep, Qt::SkipEmptyParts);
    for (QString part : parts) {
        part = part.trimmed();
        while (part.startsWith(QLatin1Char('#'))) {
            part.remove(0, 1);
        }
        part = part.trimmed();
        if (part.isEmpty()) {
            continue;
        }
        const QString low = part.toLower();
        if (!seen_lower.contains(low)) {
            seen_lower.insert(low);
            result.push_back(part.toStdString());
        }
    }
    return result;
}

inline QString formatTagsString(const std::vector<std::string>& tags) {
    QStringList list;
    list.reserve(static_cast<int>(tags.size()));
    for (const auto& t : tags) {
        const QString qt = QString::fromStdString(t).trimmed();
        if (!qt.isEmpty()) {
            list.push_back(qt);
        }
    }
    return list.join(QStringLiteral(", "));
}

inline QString formatTagsBadge(const std::vector<std::string>& tags) {
    if (tags.empty()) {
        return {};
    }
    QStringList shown;
    const size_t limit = std::min<size_t>(tags.size(), 3);
    for (size_t i = 0; i < limit; ++i) {
        const QString qt = QString::fromStdString(tags[i]).trimmed();
        if (!qt.isEmpty()) {
            shown.push_back(QLatin1Char('#') + qt);
        }
    }
    if (shown.isEmpty()) {
        return {};
    }
    if (tags.size() > limit) {
        shown.push_back(QStringLiteral("..."));
    }
    return QStringLiteral(" [%1]").arg(shown.join(QLatin1Char(' ')));
}

inline QStringList collectSongBlockTags(const Song& song) {
    QSet<QString> seen_lower;
    QStringList out;
    for (const auto& [_, blk] : song.blocks) {
        for (const auto& t : blk.tags) {
            const QString qt = QString::fromStdString(t).trimmed();
            if (qt.isEmpty()) continue;
            const QString low = qt.toLower();
            if (!seen_lower.contains(low)) {
                seen_lower.insert(low);
                out.push_back(qt);
            }
        }
    }
    out.sort(Qt::CaseInsensitive);
    return out;
}

inline bool matchesBlockFilter(const MidiBlock& blk,
                               const QString& id_qstr,
                               const QString& query,
                               const QString& selected_tag) {
    if (!selected_tag.isEmpty()) {
        bool has_tag = false;
        for (const auto& t : blk.tags) {
            if (QString::fromStdString(t).compare(selected_tag, Qt::CaseInsensitive) == 0) {
                has_tag = true;
                break;
            }
        }
        if (!has_tag) {
            return false;
        }
    }

    const QString trimmed = query.trimmed();
    if (trimmed.isEmpty()) {
        return true;
    }

    const QString qname = QString::fromStdString(blk.name);
    const QString qdesc = QString::fromStdString(blk.description);
    static const QRegularExpression kWs(QStringLiteral(R"(\s+)"));
    const QStringList tokens = trimmed.split(kWs, Qt::SkipEmptyParts);
    for (const QString& tok : tokens) {
        if (tok.startsWith(QLatin1Char('#'))) {
            const QString tag_q = tok.mid(1);
            if (tag_q.isEmpty()) {
                continue;
            }
            bool matched_tag = false;
            for (const auto& t : blk.tags) {
                if (QString::fromStdString(t).contains(tag_q, Qt::CaseInsensitive)) {
                    matched_tag = true;
                    break;
                }
            }
            if (!matched_tag) {
                return false;
            }
        } else {
            bool matched = id_qstr.contains(tok, Qt::CaseInsensitive) ||
                           qname.contains(tok, Qt::CaseInsensitive) ||
                           qdesc.contains(tok, Qt::CaseInsensitive);
            if (!matched) {
                for (const auto& t : blk.tags) {
                    if (QString::fromStdString(t).contains(tok, Qt::CaseInsensitive)) {
                        matched = true;
                        break;
                    }
                }
            }
            if (!matched) {
                return false;
            }
        }
    }
    return true;
}

inline QString buildBlockItemTooltip(int disp_id,
                                     const QString& qid,
                                     const MidiBlock& blk,
                                     const QString& hint) {
    const QString qname = blk.name.empty() ? qid : QString::fromStdString(blk.name);
    QString tip = QStringLiteral("#%1  %2 (%3)").arg(disp_id).arg(qname, qid);
    if (!blk.tags.empty()) {
        tip += QStringLiteral("\nTags: %1").arg(formatTagsString(blk.tags));
    }
    if (!blk.description.empty()) {
        tip += QStringLiteral("\nDesc: %1").arg(QString::fromStdString(blk.description));
    }
    if (!hint.isEmpty()) {
        tip += QStringLiteral("\n%1").arg(hint);
    }
    return tip;
}

}  // namespace midiseq::gui
