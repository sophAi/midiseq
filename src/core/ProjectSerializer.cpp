#include "midiseq/ProjectSerializer.hpp"

#include "midiseq/MidiBlock.hpp"
#include "midiseq/MidiProcessor.hpp"
#include "midiseq/SysEx.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <iomanip>
#include <map>
#include <memory>
#include <sstream>
#include <variant>
#include <vector>

namespace midiseq {

namespace {

// ===========================================================================
// Minimal self-contained JSON DOM + Parser + Pretty Writer
// ===========================================================================
struct JsonValue;
using JsonArray = std::vector<JsonValue>;
using JsonObject = std::map<std::string, JsonValue>;

struct JsonValue {
    using Storage = std::variant<std::nullptr_t, bool, double, std::string, JsonArray, JsonObject>;
    Storage data = nullptr;

    JsonValue() = default;
    JsonValue(std::nullptr_t) : data(nullptr) {}
    JsonValue(bool b) : data(b) {}
    JsonValue(int i) : data(static_cast<double>(i)) {}
    JsonValue(int64_t i) : data(static_cast<double>(i)) {}
    JsonValue(uint64_t u) : data(static_cast<double>(u)) {}
    JsonValue(double d) : data(d) {}
    JsonValue(const char* s) : data(std::string(s)) {}
    JsonValue(std::string s) : data(std::move(s)) {}
    JsonValue(JsonArray a) : data(std::move(a)) {}
    JsonValue(JsonObject o) : data(std::move(o)) {}

    bool isNull() const noexcept { return std::holds_alternative<std::nullptr_t>(data); }
    bool isBool() const noexcept { return std::holds_alternative<bool>(data); }
    bool isNumber() const noexcept { return std::holds_alternative<double>(data); }
    bool isString() const noexcept { return std::holds_alternative<std::string>(data); }
    bool isArray() const noexcept { return std::holds_alternative<JsonArray>(data); }
    bool isObject() const noexcept { return std::holds_alternative<JsonObject>(data); }

    bool asBool(bool fallback = false) const noexcept {
        return isBool() ? std::get<bool>(data) : fallback;
    }
    double asDouble(double fallback = 0.0) const noexcept {
        return isNumber() ? std::get<double>(data) : fallback;
    }
    int64_t asInt64(int64_t fallback = 0) const noexcept {
        return isNumber() ? static_cast<int64_t>(std::llround(std::get<double>(data))) : fallback;
    }
    int asInt(int fallback = 0) const noexcept {
        return static_cast<int>(asInt64(fallback));
    }
    std::string asString(const std::string& fallback = {}) const {
        return isString() ? std::get<std::string>(data) : fallback;
    }
    const JsonArray* asArray() const noexcept {
        return isArray() ? &std::get<JsonArray>(data) : nullptr;
    }
    const JsonObject* asObject() const noexcept {
        return isObject() ? &std::get<JsonObject>(data) : nullptr;
    }

    const JsonValue* get(const std::string& key) const noexcept {
        const auto* obj = asObject();
        if (!obj) return nullptr;
        auto it = obj->find(key);
        return (it != obj->end()) ? &it->second : nullptr;
    }
};

void writeEscapedString(std::ostringstream& oss, const std::string& s) {
    oss << '"';
    for (unsigned char c : s) {
        switch (c) {
            case '"':  oss << "\\\""; break;
            case '\\': oss << "\\\\"; break;
            case '\b': oss << "\\b"; break;
            case '\f': oss << "\\f"; break;
            case '\n': oss << "\\n"; break;
            case '\r': oss << "\\r"; break;
            case '\t': oss << "\\t"; break;
            default:
                if (c < 0x20) {
                    oss << "\\u" << std::hex << std::setw(4) << std::setfill('0')
                        << static_cast<int>(c) << std::dec << std::setfill(' ');
                } else {
                    oss << static_cast<char>(c);
                }
                break;
        }
    }
    oss << '"';
}

void writeJson(std::ostringstream& oss, const JsonValue& v, int indent) {
    auto pad = [&](int level) {
        for (int i = 0; i < level; ++i) oss << "  ";
    };

    if (v.isNull()) {
        oss << "null";
    } else if (v.isBool()) {
        oss << (v.asBool() ? "true" : "false");
    } else if (v.isNumber()) {
        const double d = v.asDouble();
        if (std::floor(d) == d && std::abs(d) < 1e15) {
            oss << static_cast<int64_t>(d);
        } else {
            oss << std::setprecision(12) << d;
        }
    } else if (v.isString()) {
        writeEscapedString(oss, v.asString());
    } else if (const auto* arr = v.asArray()) {
        if (arr->empty()) {
            oss << "[]";
            return;
        }
        oss << "[\n";
        for (size_t i = 0; i < arr->size(); ++i) {
            pad(indent + 1);
            writeJson(oss, (*arr)[i], indent + 1);
            if (i + 1 < arr->size()) oss << ",";
            oss << "\n";
        }
        pad(indent);
        oss << "]";
    } else if (const auto* obj = v.asObject()) {
        if (obj->empty()) {
            oss << "{}";
            return;
        }
        oss << "{\n";
        size_t i = 0;
        for (const auto& [k, val] : *obj) {
            pad(indent + 1);
            writeEscapedString(oss, k);
            oss << ": ";
            writeJson(oss, val, indent + 1);
            if (++i < obj->size()) oss << ",";
            oss << "\n";
        }
        pad(indent);
        oss << "}";
    }
}

class JsonParser {
public:
    explicit JsonParser(const std::string& input) : src_(input) {}

    bool parse(JsonValue& out, std::string* error_out) {
        skipWs();
        if (!parseValue(out)) {
            if (error_out) *error_out = error_;
            return false;
        }
        skipWs();
        if (pos_ != src_.size()) {
            if (error_out) *error_out = "Unexpected trailing characters at pos " + std::to_string(pos_);
            return false;
        }
        return true;
    }

private:
    void skipWs() noexcept {
        while (pos_ < src_.size() && std::isspace(static_cast<unsigned char>(src_[pos_]))) {
            ++pos_;
        }
    }

    bool fail(const std::string& msg) {
        error_ = msg + " at pos " + std::to_string(pos_);
        return false;
    }

    bool parseValue(JsonValue& out) {
        skipWs();
        if (pos_ >= src_.size()) return fail("Unexpected end of JSON");
        const char ch = src_[pos_];
        if (ch == '{') return parseObject(out);
        if (ch == '[') return parseArray(out);
        if (ch == '"') {
            std::string s;
            if (!parseString(s)) return false;
            out = std::move(s);
            return true;
        }
        if (ch == 't') return parseLiteral("true", JsonValue(true), out);
        if (ch == 'f') return parseLiteral("false", JsonValue(false), out);
        if (ch == 'n') return parseLiteral("null", JsonValue(nullptr), out);
        if (ch == '-' || std::isdigit(static_cast<unsigned char>(ch))) return parseNumber(out);
        return fail(std::string("Unexpected token '") + ch + "'");
    }

    bool parseLiteral(const char* lit, JsonValue val, JsonValue& out) {
        const size_t len = std::char_traits<char>::length(lit);
        if (src_.compare(pos_, len, lit) != 0) {
            return fail(std::string("Expected ") + lit);
        }
        pos_ += len;
        out = std::move(val);
        return true;
    }

    bool parseString(std::string& out) {
        if (pos_ >= src_.size() || src_[pos_] != '"') return fail("Expected '\"'");
        ++pos_;
        out.clear();
        while (pos_ < src_.size()) {
            const char c = src_[pos_++];
            if (c == '"') return true;
            if (c == '\\') {
                if (pos_ >= src_.size()) return fail("Unterminated escape sequence");
                const char esc = src_[pos_++];
                switch (esc) {
                    case '"':  out.push_back('"'); break;
                    case '\\': out.push_back('\\'); break;
                    case '/':  out.push_back('/'); break;
                    case 'b':  out.push_back('\b'); break;
                    case 'f':  out.push_back('\f'); break;
                    case 'n':  out.push_back('\n'); break;
                    case 'r':  out.push_back('\r'); break;
                    case 't':  out.push_back('\t'); break;
                    case 'u': {
                        if (pos_ + 4 > src_.size()) return fail("Invalid \\u escape");
                        const std::string hex = src_.substr(pos_, 4);
                        pos_ += 4;
                        unsigned long code = std::strtoul(hex.c_str(), nullptr, 16);
                        if (code <= 0x7F) {
                            out.push_back(static_cast<char>(code));
                        } else if (code <= 0x7FF) {
                            out.push_back(static_cast<char>(0xC0 | ((code >> 6) & 0x1F)));
                            out.push_back(static_cast<char>(0x80 | (code & 0x3F)));
                        } else {
                            out.push_back(static_cast<char>(0xE0 | ((code >> 12) & 0x0F)));
                            out.push_back(static_cast<char>(0x80 | ((code >> 6) & 0x3F)));
                            out.push_back(static_cast<char>(0x80 | (code & 0x3F)));
                        }
                        break;
                    }
                    default:
                        return fail("Invalid escape character");
                }
            } else {
                out.push_back(c);
            }
        }
        return fail("Unterminated string");
    }

    bool parseNumber(JsonValue& out) {
        const char* start = src_.c_str() + pos_;
        char* end = nullptr;
        const double val = std::strtod(start, &end);
        if (end == start) return fail("Invalid number");
        pos_ = static_cast<size_t>(end - src_.c_str());
        out = val;
        return true;
    }

    bool parseArray(JsonValue& out) {
        ++pos_;  // '['
        JsonArray arr;
        skipWs();
        if (pos_ < src_.size() && src_[pos_] == ']') {
            ++pos_;
            out = std::move(arr);
            return true;
        }
        while (true) {
            JsonValue elem;
            if (!parseValue(elem)) return false;
            arr.push_back(std::move(elem));
            skipWs();
            if (pos_ >= src_.size()) return fail("Unterminated array");
            if (src_[pos_] == ']') {
                ++pos_;
                out = std::move(arr);
                return true;
            }
            if (src_[pos_] != ',') return fail("Expected ',' or ']' in array");
            ++pos_;
        }
    }

    bool parseObject(JsonValue& out) {
        ++pos_;  // '{'
        JsonObject obj;
        skipWs();
        if (pos_ < src_.size() && src_[pos_] == '}') {
            ++pos_;
            out = std::move(obj);
            return true;
        }
        while (true) {
            skipWs();
            std::string key;
            if (!parseString(key)) return false;
            skipWs();
            if (pos_ >= src_.size() || src_[pos_] != ':') return fail("Expected ':' after object key");
            ++pos_;
            JsonValue val;
            if (!parseValue(val)) return false;
            obj.insert_or_assign(std::move(key), std::move(val));
            skipWs();
            if (pos_ >= src_.size()) return fail("Unterminated object");
            if (src_[pos_] == '}') {
                ++pos_;
                out = std::move(obj);
                return true;
            }
            if (src_[pos_] != ',') return fail("Expected ',' or '}' in object");
            ++pos_;
        }
    }

    const std::string& src_;
    size_t pos_ = 0;
    std::string error_;
};

}  // namespace

std::string ProjectSerializer::toJsonString(const Song& song) {
    JsonObject root;
    root["format_version"] = kFormatVersion;
    root["bpm"] = song.bpm;
    root["root_key"] = static_cast<int>(song.root_key);
    root["scale"] = static_cast<int>(song.scale);

    // Tracks
    JsonArray tracks_arr;
    tracks_arr.reserve(kNumChannels);
    for (int ch = 0; ch < kNumChannels; ++ch) {
        const auto& tr = song.tracks[static_cast<size_t>(ch)];
        JsonObject to;
        to["channel"] = static_cast<int>(tr.channel);
        to["name"] = tr.name;
        to["mute"] = tr.mute;
        to["solo"] = tr.solo;
        to["arm"] = tr.arm;
        to["transpose"] = static_cast<int>(tr.transpose);
        tracks_arr.push_back(std::move(to));
    }
    root["tracks"] = std::move(tracks_arr);

    // Blocks (sorted by ID for deterministic diff-friendly JSON output)
    std::vector<std::string> block_ids;
    block_ids.reserve(song.blocks.size());
    for (const auto& [id, _] : song.blocks) {
        block_ids.push_back(id);
    }
    std::sort(block_ids.begin(), block_ids.end());

    JsonArray blocks_arr;
    blocks_arr.reserve(block_ids.size());
    for (const auto& bid : block_ids) {
        const auto& blk = song.blocks.at(bid);
        JsonObject bo;
        bo["id"] = blk.id;
        bo["name"] = blk.name;
        bo["default_channel"] = static_cast<int>(blk.default_channel);
        bo["length_ticks"] = static_cast<int64_t>(blk.length_ticks);
        bo["lpb"] = blk.lpb();

        JsonArray notes_arr;
        notes_arr.reserve(blk.notes().size());
        for (const auto& n : blk.notes()) {
            JsonObject no;
            no["id"] = static_cast<int64_t>(n.id);
            no["start_tick"] = static_cast<int64_t>(n.start_tick);
            no["duration_tick"] = static_cast<int64_t>(n.duration_tick);
            no["channel"] = static_cast<int>(n.channel);
            no["pitch"] = static_cast<int>(n.pitch);
            no["velocity"] = static_cast<int>(n.velocity);
            no["off_velocity"] = static_cast<int>(n.off_velocity);
            notes_arr.push_back(std::move(no));
        }
        bo["notes"] = std::move(notes_arr);

        JsonArray cc_arr;
        cc_arr.reserve(blk.ccEvents().size());
        for (const auto& cc : blk.ccEvents()) {
            JsonObject co;
            co["tick"] = static_cast<int64_t>(cc.tick);
            co["channel"] = static_cast<int>(cc.channel);
            co["cc"] = static_cast<int>(cc.cc_number);
            co["value"] = static_cast<int>(cc.value);
            cc_arr.push_back(std::move(co));
        }
        bo["cc_events"] = std::move(cc_arr);

        JsonArray proc_arr;
        const auto& chain = blk.processors();
        for (size_t i = 0; i < chain.size(); ++i) {
            const IMidiProcessor* proc = chain.stage(i);
            if (!proc) continue;
            JsonObject po;
            po["enabled"] = proc->isEnabled();
            if (const auto* sq = dynamic_cast<const ScaleQuantizerProcessor*>(proc)) {
                po["type"] = "ScaleQuantizer";
                po["root_key"] = static_cast<int>(sq->params().root_key);
                po["scale"] = static_cast<int>(sq->params().scale);
                po["follow_song_scale"] = sq->params().follow_song_scale;
            } else if (const auto* cg = dynamic_cast<const ChordGeneratorProcessor*>(proc)) {
                po["type"] = "ChordGenerator";
                po["quality"] = static_cast<int>(cg->params().quality);
                po["root_key"] = static_cast<int>(cg->params().root_key);
                po["scale"] = static_cast<int>(cg->params().scale);
                po["follow_song_scale"] = cg->params().follow_song_scale;
                po["inversion"] = cg->params().inversion;
                po["drop2"] = cg->params().drop2;
                po["octave_shift"] = cg->params().octave_shift;
                po["strum_ticks"] = static_cast<int64_t>(cg->params().strum_ticks);
                po["strum_down"] = cg->params().strum_down;
            } else if (const auto* ap = dynamic_cast<const ArpeggiatorProcessor*>(proc)) {
                po["type"] = "Arpeggiator";
                po["mode"] = static_cast<int>(ap->params().mode);
                po["step_ticks"] = static_cast<int64_t>(ap->params().step_ticks);
                po["octaves"] = ap->params().octaves;
                po["gate"] = ap->params().gate;
                po["latch"] = ap->params().latch;
                po["velocity_override"] = static_cast<int>(ap->params().velocity_override);
                po["step_mask"] = static_cast<int>(ap->params().step_mask);
                po["random_seed"] = static_cast<int64_t>(ap->params().random_seed);
            } else {
                continue;
            }
            proc_arr.push_back(std::move(po));
        }
        bo["processors"] = std::move(proc_arr);

        blocks_arr.push_back(std::move(bo));
    }
    root["blocks"] = std::move(blocks_arr);

    // Steps
    JsonArray steps_arr;
    steps_arr.reserve(song.steps.size());
    for (const auto& step : song.steps) {
        JsonObject so;
        so["label"] = step.label;
        so["length_ticks"] = static_cast<int64_t>(step.length_ticks);
        JsonArray bids;
        bids.reserve(kNumChannels);
        for (int ch = 0; ch < kNumChannels; ++ch) {
            bids.push_back(step.block_ids[static_cast<size_t>(ch)]);
        }
        so["block_ids"] = std::move(bids);
        steps_arr.push_back(std::move(so));
    }
    root["steps"] = std::move(steps_arr);

    // Embedded startup SysEx batch (e.g. syxg100-standalone transactional .syx)
    root["auto_send_startup_sysex"] = song.auto_send_startup_sysex;
    root["sysex_pacing_ms"] = song.sysex_pacing_ms;
    JsonArray syx_arr;
    syx_arr.reserve(song.startup_sysex.size());
    for (const auto& pkt : song.startup_sysex) {
        if (pkt.size() >= 2 && pkt.front() == 0xF0 && pkt.back() == 0xF7) {
            syx_arr.push_back(formatSysExHex(pkt));
        }
    }
    root["startup_sysex"] = std::move(syx_arr);

    std::ostringstream oss;
    writeJson(oss, JsonValue(std::move(root)), 0);
    oss << "\n";
    return oss.str();
}

bool ProjectSerializer::fromJsonString(const std::string& json_text,
                                       Song& out_song,
                                       std::string* error_out) {
    JsonValue root_val;
    JsonParser parser(json_text);
    if (!parser.parse(root_val, error_out)) {
        return false;
    }
    if (!root_val.isObject()) {
        if (error_out) *error_out = "Root JSON value must be an object";
        return false;
    }

    Song song;
    if (const auto* v = root_val.get("bpm")) {
        song.bpm = std::clamp(v->asDouble(120.0), 20.0, 400.0);
    }
    if (const auto* v = root_val.get("root_key")) {
        song.root_key = static_cast<uint8_t>(std::clamp(v->asInt(0), 0, 11));
    }
    if (const auto* v = root_val.get("scale")) {
        song.scale = static_cast<ScaleType>(std::clamp(v->asInt(1), 0, 8));
    }

    if (const auto* tracks = root_val.get("tracks")) {
        if (const auto* arr = tracks->asArray()) {
            for (size_t i = 0; i < std::min<size_t>(arr->size(), kNumChannels); ++i) {
                const auto& to = (*arr)[i];
                if (!to.isObject()) continue;
                auto& tr = song.tracks[i];
                if (const auto* v = to.get("channel")) tr.channel = static_cast<uint8_t>(std::clamp(v->asInt(static_cast<int>(i)), 0, 15));
                if (const auto* v = to.get("name")) tr.name = v->asString();
                if (const auto* v = to.get("mute")) tr.mute = v->asBool(false);
                if (const auto* v = to.get("solo")) tr.solo = v->asBool(false);
                if (const auto* v = to.get("arm")) tr.arm = v->asBool(false);
                if (const auto* v = to.get("transpose")) tr.transpose = static_cast<int8_t>(std::clamp(v->asInt(0), -24, 24));
            }
        }
    }

    if (const auto* blocks = root_val.get("blocks")) {
        if (const auto* arr = blocks->asArray()) {
            for (const auto& bo : *arr) {
                if (!bo.isObject()) continue;
                const std::string id = bo.get("id") ? bo.get("id")->asString() : "";
                if (id.empty()) continue;
                const std::string name = bo.get("name") ? bo.get("name")->asString() : id;
                const uint8_t ch = static_cast<uint8_t>(
                    std::clamp(bo.get("default_channel") ? bo.get("default_channel")->asInt(0) : 0, 0, 15));
                const Tick len = std::max<Tick>(
                    1, bo.get("length_ticks") ? bo.get("length_ticks")->asInt64(kPPQ * 4) : (kPPQ * 4));
                const int lpb = bo.get("lpb") ? bo.get("lpb")->asInt(4) : 4;

                auto& blk = song.createBlock(id, name, ch, len, lpb);

                if (const auto* notes_v = bo.get("notes")) {
                    if (const auto* narr = notes_v->asArray()) {
                        for (const auto& no : *narr) {
                            if (!no.isObject()) continue;
                            NoteEvent ev;
                            ev.id = static_cast<uint64_t>(std::max<int64_t>(0, no.get("id") ? no.get("id")->asInt64(0) : 0));
                            ev.start_tick = std::max<Tick>(0, no.get("start_tick") ? no.get("start_tick")->asInt64(0) : 0);
                            ev.duration_tick = std::max<Tick>(1, no.get("duration_tick") ? no.get("duration_tick")->asInt64(240) : 240);
                            ev.channel = static_cast<uint8_t>(std::clamp(no.get("channel") ? no.get("channel")->asInt(ch) : static_cast<int>(ch), 0, 15));
                            ev.pitch = static_cast<uint8_t>(std::clamp(no.get("pitch") ? no.get("pitch")->asInt(60) : 60, 0, 127));
                            ev.velocity = static_cast<uint8_t>(std::clamp(no.get("velocity") ? no.get("velocity")->asInt(100) : 100, 1, 127));
                            ev.off_velocity = static_cast<uint8_t>(std::clamp(no.get("off_velocity") ? no.get("off_velocity")->asInt(0) : 0, 0, 127));
                            blk.insertNoteWithId(ev);
                        }
                    }
                }

                if (const auto* ccs_v = bo.get("cc_events")) {
                    if (const auto* carr = ccs_v->asArray()) {
                        for (const auto& co : *carr) {
                            if (!co.isObject()) continue;
                            CCEvent cc;
                            cc.tick = std::max<Tick>(0, co.get("tick") ? co.get("tick")->asInt64(0) : 0);
                            cc.channel = static_cast<uint8_t>(std::clamp(co.get("channel") ? co.get("channel")->asInt(ch) : static_cast<int>(ch), 0, 15));
                            cc.cc_number = static_cast<uint8_t>(std::clamp(co.get("cc") ? co.get("cc")->asInt(0) : 0, 0, 127));
                            cc.value = static_cast<uint8_t>(std::clamp(co.get("value") ? co.get("value")->asInt(0) : 0, 0, 127));
                            blk.ccEventsMutable().push_back(cc);
                        }
                    }
                }

                if (const auto* procs_v = bo.get("processors")) {
                    if (const auto* parr = procs_v->asArray()) {
                        for (const auto& po : *parr) {
                            if (!po.isObject()) continue;
                            const std::string type = po.get("type") ? po.get("type")->asString() : "";
                            const bool enabled = po.get("enabled") ? po.get("enabled")->asBool(true) : true;
                            if (type == "ScaleQuantizer") {
                                ScaleQuantizerParams p;
                                if (const auto* v = po.get("root_key")) p.root_key = static_cast<uint8_t>(std::clamp(v->asInt(0), 0, 11));
                                if (const auto* v = po.get("scale")) p.scale = static_cast<ScaleType>(std::clamp(v->asInt(1), 0, 8));
                                if (const auto* v = po.get("follow_song_scale")) p.follow_song_scale = v->asBool(false);
                                auto proc = std::make_unique<ScaleQuantizerProcessor>(p);
                                proc->setEnabled(enabled);
                                blk.processors().add(std::move(proc));
                            } else if (type == "ChordGenerator") {
                                ChordParams p;
                                if (const auto* v = po.get("quality")) p.quality = static_cast<ChordQuality>(std::clamp(v->asInt(0), 0, 11));
                                if (const auto* v = po.get("root_key")) p.root_key = static_cast<uint8_t>(std::clamp(v->asInt(0), 0, 11));
                                if (const auto* v = po.get("scale")) p.scale = static_cast<ScaleType>(std::clamp(v->asInt(1), 0, 8));
                                if (const auto* v = po.get("follow_song_scale")) p.follow_song_scale = v->asBool(false);
                                if (const auto* v = po.get("inversion")) p.inversion = v->asInt(0);
                                if (const auto* v = po.get("drop2")) p.drop2 = v->asBool(false);
                                if (const auto* v = po.get("octave_shift")) p.octave_shift = v->asInt(0);
                                if (const auto* v = po.get("strum_ticks")) p.strum_ticks = std::max<Tick>(0, v->asInt64(0));
                                if (const auto* v = po.get("strum_down")) p.strum_down = v->asBool(false);
                                auto proc = std::make_unique<ChordGeneratorProcessor>(p);
                                proc->setEnabled(enabled);
                                blk.processors().add(std::move(proc));
                            } else if (type == "Arpeggiator") {
                                ArpParams p;
                                if (const auto* v = po.get("mode")) p.mode = static_cast<ArpMode>(std::clamp(v->asInt(0), 0, 6));
                                if (const auto* v = po.get("step_ticks")) p.step_ticks = std::max<Tick>(1, v->asInt64(kPPQ / 4));
                                if (const auto* v = po.get("octaves")) p.octaves = std::clamp(v->asInt(1), 1, 4);
                                if (const auto* v = po.get("gate")) p.gate = std::clamp(v->asDouble(0.75), 0.05, 1.0);
                                if (const auto* v = po.get("latch")) p.latch = v->asBool(false);
                                if (const auto* v = po.get("velocity_override")) p.velocity_override = static_cast<uint8_t>(std::clamp(v->asInt(0), 0, 127));
                                if (const auto* v = po.get("step_mask")) p.step_mask = static_cast<uint16_t>(v->asInt(0xFFFF) & 0xFFFF);
                                if (const auto* v = po.get("random_seed")) p.random_seed = static_cast<uint32_t>(v->asInt64(12345));
                                auto proc = std::make_unique<ArpeggiatorProcessor>(p);
                                proc->setEnabled(enabled);
                                blk.processors().add(std::move(proc));
                            }
                        }
                    }
                }
            }
        }
    }

    if (const auto* steps = root_val.get("steps")) {
        if (const auto* sarr = steps->asArray()) {
            for (const auto& so : *sarr) {
                if (!so.isObject()) continue;
                const std::string label = so.get("label") ? so.get("label")->asString() : "";
                const Tick len = std::max<Tick>(
                    1, so.get("length_ticks") ? so.get("length_ticks")->asInt64(4 * 4 * kPPQ) : (4 * 4 * kPPQ));
                const size_t idx = song.addStep(len, label);
                if (const auto* bids = so.get("block_ids")) {
                    if (const auto* barr = bids->asArray()) {
                        for (size_t ch = 0; ch < std::min<size_t>(barr->size(), kNumChannels); ++ch) {
                            song.setCell(idx, static_cast<uint8_t>(ch), (*barr)[ch].asString());
                        }
                    }
                }
            }
        }
    }

    if (const auto* v = root_val.get("auto_send_startup_sysex")) {
        song.auto_send_startup_sysex = v->asBool(true);
    }
    if (const auto* v = root_val.get("sysex_pacing_ms")) {
        song.sysex_pacing_ms = std::clamp(v->asInt(3), 1, 50);
    }
    if (const auto* syx_v = root_val.get("startup_sysex")) {
        if (const auto* sarr = syx_v->asArray()) {
            for (const auto& item : *sarr) {
                if (!item.isString()) continue;
                std::vector<uint8_t> pkt;
                if (parseSysExHex(item.asString(), pkt)) {
                    song.startup_sysex.push_back(std::move(pkt));
                }
            }
        }
    }

    out_song = std::move(song);
    return true;
}

bool ProjectSerializer::saveToFile(const std::string& path,
                                   const Song& song,
                                   std::string* error_out) {
    std::ofstream ofs(path, std::ios::out | std::ios::trunc);
    if (!ofs.is_open()) {
        if (error_out) *error_out = "Failed to open project file for writing: " + path;
        return false;
    }
    ofs << toJsonString(song);
    if (!ofs.good()) {
        if (error_out) *error_out = "Failed writing project file: " + path;
        return false;
    }
    return true;
}

bool ProjectSerializer::loadFromFile(const std::string& path,
                                     Song& out_song,
                                     std::string* error_out) {
    std::ifstream ifs(path);
    if (!ifs.is_open()) {
        if (error_out) *error_out = "Failed to open project file for reading: " + path;
        return false;
    }
    std::ostringstream oss;
    oss << ifs.rdbuf();
    return fromJsonString(oss.str(), out_song, error_out);
}

}  // namespace midiseq
