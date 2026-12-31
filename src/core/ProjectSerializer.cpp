#include "midiseq/ProjectSerializer.hpp"

#include "midiseq/MidiBlock.hpp"
#include "midiseq/MidiProcessor.hpp"
#include "midiseq/SysEx.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <limits>
#include <locale>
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
        if (!isNumber()) return fallback;
        const double d = std::get<double>(data);
        return std::isfinite(d) ? d : fallback;
    }
    int64_t asInt64(int64_t fallback = 0) const noexcept {
        if (!isNumber()) return fallback;
        const double d = std::get<double>(data);
        if (!std::isfinite(d)) return fallback;
        if (d <= static_cast<double>(std::numeric_limits<int64_t>::min())) {
            return std::numeric_limits<int64_t>::min();
        }
        if (d >= 9.223372036854774e18) {
            return std::numeric_limits<int64_t>::max();
        }
        return static_cast<int64_t>(std::llround(d));
    }
    int asInt(int fallback = 0) const noexcept {
        const int64_t v = asInt64(fallback);
        return static_cast<int>(std::clamp<int64_t>(
            v, std::numeric_limits<int>::min(), std::numeric_limits<int>::max()));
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
        if (!std::isfinite(d)) {
            oss << "0";
        } else if (std::floor(d) == d && std::abs(d) < 1e15) {
            oss << static_cast<int64_t>(d);
        } else {
            oss << std::setprecision(15) << d;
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

void writeCompactJson(std::ostringstream& oss, const JsonValue& v) {
    if (v.isNull()) {
        oss << "null";
    } else if (v.isBool()) {
        oss << (v.asBool() ? "true" : "false");
    } else if (v.isNumber()) {
        const double d = v.asDouble();
        if (!std::isfinite(d)) {
            oss << "0";
        } else if (std::floor(d) == d && std::abs(d) < 1e15) {
            oss << static_cast<int64_t>(d);
        } else {
            oss << std::setprecision(15) << d;
        }
    } else if (v.isString()) {
        writeEscapedString(oss, v.asString());
    } else if (const auto* arr = v.asArray()) {
        oss << "[";
        for (size_t i = 0; i < arr->size(); ++i) {
            if (i > 0) oss << ",";
            writeCompactJson(oss, (*arr)[i]);
        }
        oss << "]";
    } else if (const auto* obj = v.asObject()) {
        oss << "{";
        size_t i = 0;
        for (const auto& [k, val] : *obj) {
            if (i++ > 0) oss << ",";
            writeEscapedString(oss, k);
            oss << ":";
            writeCompactJson(oss, val);
        }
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

    static constexpr int kMaxDepth = 64;

    bool parseValue(JsonValue& out, int depth = 0) {
        if (depth > kMaxDepth) return fail("Maximum JSON nesting depth exceeded");
        skipWs();
        if (pos_ >= src_.size()) return fail("Unexpected end of JSON");
        const char ch = src_[pos_];
        if (ch == '{') return parseObject(out, depth + 1);
        if (ch == '[') return parseArray(out, depth + 1);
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
                        auto parseHex4 = [&](uint32_t& code_out) -> bool {
                            if (pos_ + 4 > src_.size()) return false;
                            uint32_t code = 0;
                            for (int k = 0; k < 4; ++k) {
                                const unsigned char hc = static_cast<unsigned char>(src_[pos_ + k]);
                                if (!std::isxdigit(hc)) return false;
                                code <<= 4;
                                if (hc >= '0' && hc <= '9') code |= (hc - '0');
                                else if (hc >= 'a' && hc <= 'f') code |= (10u + hc - 'a');
                                else code |= (10u + hc - 'A');
                            }
                            pos_ += 4;
                            code_out = code;
                            return true;
                        };
                        uint32_t code = 0;
                        if (!parseHex4(code)) return fail("Invalid \\u escape");
                        if (code >= 0xD800u && code <= 0xDBFFu) {
                            if (pos_ + 2 > src_.size() || src_[pos_] != '\\' || src_[pos_ + 1] != 'u') {
                                return fail("Missing low surrogate in \\u escape");
                            }
                            pos_ += 2;
                            uint32_t low = 0;
                            if (!parseHex4(low) || low < 0xDC00u || low > 0xDFFFu) {
                                return fail("Invalid low surrogate in \\u escape");
                            }
                            code = 0x10000u + (((code - 0xD800u) << 10) | (low - 0xDC00u));
                        } else if (code >= 0xDC00u && code <= 0xDFFFu) {
                            return fail("Unexpected lone low surrogate");
                        }
                        if (code <= 0x7Fu) {
                            out.push_back(static_cast<char>(code));
                        } else if (code <= 0x7FFu) {
                            out.push_back(static_cast<char>(0xC0u | ((code >> 6) & 0x1Fu)));
                            out.push_back(static_cast<char>(0x80u | (code & 0x3Fu)));
                        } else if (code <= 0xFFFFu) {
                            out.push_back(static_cast<char>(0xE0u | ((code >> 12) & 0x0Fu)));
                            out.push_back(static_cast<char>(0x80u | ((code >> 6) & 0x3Fu)));
                            out.push_back(static_cast<char>(0x80u | (code & 0x3Fu)));
                        } else {
                            out.push_back(static_cast<char>(0xF0u | ((code >> 18) & 0x07u)));
                            out.push_back(static_cast<char>(0x80u | ((code >> 12) & 0x3Fu)));
                            out.push_back(static_cast<char>(0x80u | ((code >> 6) & 0x3Fu)));
                            out.push_back(static_cast<char>(0x80u | (code & 0x3Fu)));
                        }
                        break;
                    }
                    default:
                        return fail("Invalid escape character");
                }
            } else if (static_cast<unsigned char>(c) < 0x20u) {
                return fail("Unescaped control character in string");
            } else {
                out.push_back(c);
            }
        }
        return fail("Unterminated string");
    }

    bool parseNumber(JsonValue& out) {
        const size_t start = pos_;
        // Validate strict RFC 8259 number grammar (reject NaN, Inf, hex floats, leading zeros).
        if (pos_ < src_.size() && src_[pos_] == '-') ++pos_;
        if (pos_ >= src_.size() || !std::isdigit(static_cast<unsigned char>(src_[pos_]))) {
            return fail("Invalid number");
        }
        if (src_[pos_] == '0') {
            ++pos_;
            if (pos_ < src_.size() && std::isdigit(static_cast<unsigned char>(src_[pos_]))) {
                return fail("Leading zero in number");
            }
        } else {
            while (pos_ < src_.size() && std::isdigit(static_cast<unsigned char>(src_[pos_]))) ++pos_;
        }
        if (pos_ < src_.size() && src_[pos_] == '.') {
            ++pos_;
            if (pos_ >= src_.size() || !std::isdigit(static_cast<unsigned char>(src_[pos_]))) {
                return fail("Invalid fractional part in number");
            }
            while (pos_ < src_.size() && std::isdigit(static_cast<unsigned char>(src_[pos_]))) ++pos_;
        }
        if (pos_ < src_.size() && (src_[pos_] == 'e' || src_[pos_] == 'E')) {
            ++pos_;
            if (pos_ < src_.size() && (src_[pos_] == '+' || src_[pos_] == '-')) ++pos_;
            if (pos_ >= src_.size() || !std::isdigit(static_cast<unsigned char>(src_[pos_]))) {
                return fail("Invalid exponent in number");
            }
            while (pos_ < src_.size() && std::isdigit(static_cast<unsigned char>(src_[pos_]))) ++pos_;
        }
        const std::string num_str = src_.substr(start, pos_ - start);
        std::istringstream iss(num_str);
        iss.imbue(std::locale::classic());
        double val = 0.0;
        if (!(iss >> val) || !std::isfinite(val)) {
            return fail("Number out of finite range");
        }
        out = val;
        return true;
    }

    bool parseArray(JsonValue& out, int depth) {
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
            if (!parseValue(elem, depth)) return false;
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

    bool parseObject(JsonValue& out, int depth) {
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
            if (!parseValue(val, depth)) return false;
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

std::string currentIsoTimestampUtc() {
    const std::time_t now = std::time(nullptr);
    std::tm utc{};
#if defined(_WIN32)
    gmtime_s(&utc, &now);
#else
    gmtime_r(&now, &utc);
#endif
    char buf[32];
    if (std::strftime(buf, sizeof(buf), "%Y-%m-%dT%H:%M:%SZ", &utc) == 0) {
        return {};
    }
    return buf;
}

bool writeProcessorParams(const IMidiProcessor& proc, std::string& out_type, JsonObject& po) {
    if (const auto* sq = dynamic_cast<const ScaleQuantizerProcessor*>(&proc)) {
        out_type = "ScaleQuantizer";
        po["root_key"] = static_cast<int>(sq->params().root_key);
        po["scale"] = static_cast<int>(sq->params().scale);
        po["follow_song_scale"] = sq->params().follow_song_scale;
        return true;
    }
    if (const auto* cg = dynamic_cast<const ChordGeneratorProcessor*>(&proc)) {
        out_type = "ChordGenerator";
        po["quality"] = static_cast<int>(cg->params().quality);
        po["root_key"] = static_cast<int>(cg->params().root_key);
        po["scale"] = static_cast<int>(cg->params().scale);
        po["follow_song_scale"] = cg->params().follow_song_scale;
        po["inversion"] = cg->params().inversion;
        po["drop2"] = cg->params().drop2;
        po["octave_shift"] = cg->params().octave_shift;
        po["strum_ticks"] = static_cast<int64_t>(cg->params().strum_ticks);
        po["strum_down"] = cg->params().strum_down;
        return true;
    }
    if (const auto* cp = dynamic_cast<const ChordProgressionProcessor*>(&proc)) {
        out_type = "ChordProgression";
        po["source"] = static_cast<int>(cp->params().source);
        po["trigger_mode"] = static_cast<int>(cp->params().trigger_mode);
        po["preset"] = static_cast<int>(cp->params().preset);
        po["root_key"] = static_cast<int>(cp->params().root_key);
        po["scale"] = static_cast<int>(cp->params().scale);
        po["follow_song_scale"] = cp->params().follow_song_scale;
        po["chord_ticks"] = static_cast<int64_t>(cp->params().chord_ticks);
        po["gate"] = cp->params().gate;
        po["base_octave"] = cp->params().base_octave;
        po["velocity"] = static_cast<int>(cp->params().velocity);
        po["markov_length"] = cp->params().markov_length;
        po["markov_tension"] = cp->params().markov_tension;
        po["random_seed"] = static_cast<int64_t>(cp->params().random_seed);
        po["custom_degrees"] = cp->params().custom_degrees;
        return true;
    }
    if (const auto* dp = dynamic_cast<const DrumPatternProcessor*>(&proc)) {
        const auto& p = dp->params();
        out_type = "DrumPattern";
        po["source"] = static_cast<int>(p.source);
        po["preset"] = static_cast<int>(p.preset);
        po["time_feel"] = static_cast<int>(p.time_feel);
        po["input_mode"] = static_cast<int>(p.input_mode);
        po["force_channel_10"] = p.force_channel_10;
        po["kick_density"] = p.kick_density;
        po["snare_density"] = p.snare_density;
        po["hat_density"] = p.hat_density;
        po["ghost_amount"] = p.ghost_amount;
        po["fill_every_bars"] = p.fill_every_bars;
        po["fill_intensity"] = p.fill_intensity;
        po["crash_after_fill"] = p.crash_after_fill;
        po["hihat_choke"] = p.hihat_choke;
        po["swing_pct"] = p.swing_pct;
        po["humanize_ticks"] = p.humanize_ticks;
        po["humanize_vel"] = p.humanize_vel;
        po["base_velocity"] = static_cast<int>(p.base_velocity);
        po["random_seed"] = static_cast<int64_t>(p.random_seed);
        po["crash_pitch"] = static_cast<int>(p.crash_pitch);
        po["tom_hi_pitch"] = static_cast<int>(p.tom_hi_pitch);
        po["tom_mid_pitch"] = static_cast<int>(p.tom_mid_pitch);
        po["tom_low_pitch"] = static_cast<int>(p.tom_low_pitch);

        JsonArray vp_arr;
        JsonArray vm_arr;
        JsonArray eu_arr;
        JsonArray cg_arr;
        for (size_t v = 0; v < kNumDrumVoices; ++v) {
            vp_arr.emplace_back(static_cast<int>(p.voice_pitches[v]));
            vm_arr.emplace_back(p.voice_muted[v]);
            JsonObject eo;
            eo["steps"] = p.euclidean[v].steps;
            eo["pulses"] = p.euclidean[v].pulses;
            eo["rotation"] = p.euclidean[v].rotation;
            eu_arr.emplace_back(std::move(eo));
            std::string row_str(16, '0');
            for (size_t s = 0; s < 16; ++s) {
                const uint8_t lvl = std::min<uint8_t>(3, p.custom_grid[v][s]);
                row_str[s] = static_cast<char>('0' + lvl);
            }
            cg_arr.emplace_back(std::move(row_str));
        }
        po["voice_pitches"] = std::move(vp_arr);
        po["voice_muted"] = std::move(vm_arr);
        po["euclidean"] = std::move(eu_arr);
        po["custom_grid"] = std::move(cg_arr);
        return true;
    }
    if (const auto* bp = dynamic_cast<const BasslineProcessor*>(&proc)) {
        const auto& p = bp->params();
        out_type = "BasslineGenerator";
        po["source"] = static_cast<int>(p.source);
        po["preset"] = static_cast<int>(p.preset);
        po["follow_song_scale"] = p.follow_song_scale;
        po["root_key"] = static_cast<int>(p.root_key);
        po["scale"] = static_cast<int>(p.scale);
        po["octave_shift"] = p.octave_shift;
        po["min_pitch"] = static_cast<int>(p.min_pitch);
        po["max_pitch"] = static_cast<int>(p.max_pitch);
        po["density"] = p.density;
        po["octave_jump_pct"] = p.octave_jump_pct;
        po["approach_pct"] = p.approach_pct;
        po["ghost_pct"] = p.ghost_pct;
        po["slide_pct"] = p.slide_pct;
        po["gate_pct"] = p.gate_pct;
        po["swing_pct"] = p.swing_pct;
        po["base_velocity"] = static_cast<int>(p.base_velocity);
        po["accent_boost"] = p.accent_boost;
        po["random_seed"] = static_cast<int64_t>(p.random_seed);
        std::string modes_str(16, '0');
        std::string roles_str(16, '0');
        for (size_t s = 0; s < 16; ++s) {
            modes_str[s] = static_cast<char>('0' + std::min<uint8_t>(4, p.custom_modes[s]));
            roles_str[s] = static_cast<char>('0' + std::min<uint8_t>(5, p.custom_roles[s]));
        }
        po["custom_modes"] = std::move(modes_str);
        po["custom_roles"] = std::move(roles_str);
        return true;
    }
    if (const auto* rc = dynamic_cast<const RhythmCompProcessor*>(&proc)) {
        const auto& p = rc->params();
        out_type = "RhythmComp";
        po["source"] = static_cast<int>(p.source);
        po["preset"] = static_cast<int>(p.preset);
        po["time_feel"] = static_cast<int>(p.time_feel);
        po["voicing_split"] = static_cast<int>(p.voicing_split);
        po["density"] = p.density;
        po["gate_pct"] = p.gate_pct;
        po["ghost_vel_pct"] = p.ghost_vel_pct;
        po["accent_boost"] = p.accent_boost;
        po["strum_mode"] = static_cast<int>(p.strum_mode);
        po["strum_ticks"] = static_cast<int64_t>(p.strum_ticks);
        po["swing_pct"] = p.swing_pct;
        po["random_seed"] = static_cast<int64_t>(p.random_seed);
        std::string steps_str(16, '0');
        for (size_t s = 0; s < 16; ++s) {
            steps_str[s] = static_cast<char>('0' + std::min<uint8_t>(4, p.custom_steps[s]));
        }
        po["custom_steps"] = std::move(steps_str);
        return true;
    }
    if (const auto* gh = dynamic_cast<const GrooveHumanizerProcessor*>(&proc)) {
        const auto& p = gh->params();
        out_type = "GrooveHumanizer";
        po["swing_grid"] = static_cast<int>(p.swing_grid);
        po["swing_pct"] = p.swing_pct;
        po["pocket_ticks"] = p.pocket_ticks;
        po["accent_preset"] = static_cast<int>(p.accent_preset);
        po["accent_depth"] = p.accent_depth;
        po["humanize_ticks"] = p.humanize_ticks;
        po["humanize_vel"] = p.humanize_vel;
        po["preserve_chords"] = p.preserve_chords;
        po["random_seed"] = static_cast<int64_t>(p.random_seed);
        return true;
    }
    if (const auto* mm = dynamic_cast<const MidiModulatorProcessor*>(&proc)) {
        const auto& p = mm->params();
        out_type = "MidiModulator";
        po["cc_number"] = static_cast<int>(p.cc_number);
        po["waveform"] = static_cast<int>(p.waveform);
        po["trigger_mode"] = static_cast<int>(p.trigger_mode);
        po["rate_ticks"] = static_cast<int64_t>(p.rate_ticks);
        po["min_val"] = static_cast<int>(p.min_val);
        po["max_val"] = static_cast<int>(p.max_val);
        po["curve_shape"] = p.curve_shape;
        po["phase_deg"] = p.phase_deg;
        po["resolution_ticks"] = static_cast<int64_t>(p.resolution_ticks);
        po["min_delta"] = p.min_delta;
        JsonArray sv_arr;
        for (uint8_t sv : p.step_values) {
            sv_arr.emplace_back(static_cast<int>(sv));
        }
        po["step_values"] = std::move(sv_arr);
        return true;
    }
    if (const auto* me = dynamic_cast<const MidiNoteEchoProcessor*>(&proc)) {
        const auto& p = me->params();
        out_type = "MidiNoteEcho";
        po["delay_ticks"] = static_cast<int64_t>(p.delay_ticks);
        po["repeats"] = p.repeats;
        po["vel_decay_pct"] = p.vel_decay_pct;
        po["gate_scale_pct"] = p.gate_scale_pct;
        po["pitch_step"] = p.pitch_step;
        po["quantize_to_scale"] = p.quantize_to_scale;
        po["follow_song_scale"] = p.follow_song_scale;
        po["root_key"] = static_cast<int>(p.root_key);
        po["scale"] = static_cast<int>(p.scale);
        po["dry_through"] = p.dry_through;
        po["probability_pct"] = p.probability_pct;
        po["swing_pct"] = p.swing_pct;
        po["random_seed"] = static_cast<int64_t>(p.random_seed);
        return true;
    }
    if (const auto* cv = dynamic_cast<const ChordVariationProcessor*>(&proc)) {
        out_type = "ChordVariation";
        po["style"] = static_cast<int>(cv->params().style);
        po["voice_leading"] = static_cast<int>(cv->params().voice_leading);
        po["variation_mode"] = static_cast<int>(cv->params().variation_mode);
        po["inversion_offset"] = cv->params().inversion_offset;
        po["min_pitch"] = static_cast<int>(cv->params().min_pitch);
        po["max_pitch"] = static_cast<int>(cv->params().max_pitch);
        po["guitar_min_fret"] = cv->params().guitar_min_fret;
        po["guitar_max_fret"] = cv->params().guitar_max_fret;
        po["cluster_window_ticks"] = static_cast<int64_t>(cv->params().cluster_window_ticks);
        po["strum_ticks"] = static_cast<int64_t>(cv->params().strum_ticks);
        po["strum_down"] = cv->params().strum_down;
        po["random_seed"] = static_cast<int64_t>(cv->params().random_seed);
        return true;
    }
    if (const auto* co = dynamic_cast<const ChordOptimizerProcessor*>(&proc)) {
        const auto& p = co->params();
        out_type = "ChordOptimizer";
        po["preset"] = static_cast<int>(p.preset);
        po["voicing_pool"] = static_cast<int>(p.voicing_pool);
        po["bass_strategy"] = static_cast<int>(p.bass_strategy);
        po["min_pitch"] = static_cast<int>(p.min_pitch);
        po["max_pitch"] = static_cast<int>(p.max_pitch);
        po["target_center"] = static_cast<int>(p.target_center);
        po["openness_pct"] = p.openness_pct;
        po["common_tone_weight_pct"] = p.common_tone_weight_pct;
        po["top_contour"] = static_cast<int>(p.top_contour);
        po["loop_aware"] = p.loop_aware;
        po["low_interval_guard"] = p.low_interval_guard;
        po["keep_top_melody"] = p.keep_top_melody;
        po["cluster_window_ticks"] = static_cast<int64_t>(p.cluster_window_ticks);
        return true;
    }
    if (const auto* ap = dynamic_cast<const ArpeggiatorProcessor*>(&proc)) {
        out_type = "Arpeggiator";
        po["mode"] = static_cast<int>(ap->params().mode);
        po["step_ticks"] = static_cast<int64_t>(ap->params().step_ticks);
        po["octaves"] = ap->params().octaves;
        po["gate"] = ap->params().gate;
        po["latch"] = ap->params().latch;
        po["velocity_override"] = static_cast<int>(ap->params().velocity_override);
        po["step_mask"] = static_cast<int>(ap->params().step_mask);
        po["random_seed"] = static_cast<int64_t>(ap->params().random_seed);
        return true;
    }
    return false;
}

std::unique_ptr<IMidiProcessor> createProcessorFromParams(const std::string& type,
                                                          bool enabled,
                                                          const JsonValue& po);

void writeCcBindings(const IMidiProcessor& proc, JsonObject& po) {
    const auto& bindings = proc.ccBindings();
    if (bindings.empty()) {
        return;
    }
    JsonArray arr;
    arr.reserve(bindings.size());
    for (const auto& b : bindings) {
        JsonObject bo;
        bo["cc"] = static_cast<int>(b.cc_number);
        bo["param"] = b.param_id;
        bo["mode"] = static_cast<int>(b.mode);
        bo["out_min"] = b.out_min;
        bo["out_max"] = b.out_max;
        bo["invert"] = b.invert;
        bo["enabled"] = b.enabled;
        arr.emplace_back(std::move(bo));
    }
    po["cc_bindings"] = std::move(arr);
}

void readCcBindings(const JsonValue& po, IMidiProcessor& proc) {
    const auto* v = po.get("cc_bindings");
    if (!v || !v->asArray()) {
        return;
    }
    for (const auto& bo : *v->asArray()) {
        if (!bo.isObject()) continue;
        const auto* param_v = bo.get("param");
        if (!param_v) continue;
        const std::string param_id = param_v->asString();
        if (param_id.empty()) continue;
        CcParamBinding b;
        b.param_id = param_id;
        if (const auto* cc_v = bo.get("cc")) {
            b.cc_number = static_cast<uint8_t>(std::clamp(cc_v->asInt(50), 0, 127));
        }
        if (const auto* mode_v = bo.get("mode")) {
            b.mode = static_cast<CcMapMode>(std::clamp(mode_v->asInt(0), 0, 2));
        }
        if (const auto* mn_v = bo.get("out_min")) b.out_min = mn_v->asDouble(0.0);
        if (const auto* mx_v = bo.get("out_max")) b.out_max = mx_v->asDouble(1.0);
        if (const auto* inv_v = bo.get("invert")) b.invert = inv_v->asBool(false);
        if (const auto* en_v = bo.get("enabled")) b.enabled = en_v->asBool(true);
        proc.setCcBinding(b);
    }
}

std::unique_ptr<IMidiProcessor> createProcessorFromParams(const std::string& type,
                                                          bool enabled,
                                                          const JsonValue& po) {
    if (type == "ScaleQuantizer") {
        ScaleQuantizerParams p;
        if (const auto* v = po.get("root_key")) p.root_key = static_cast<uint8_t>(std::clamp(v->asInt(0), 0, 11));
        if (const auto* v = po.get("scale")) p.scale = static_cast<ScaleType>(std::clamp(v->asInt(1), 0, 8));
        if (const auto* v = po.get("follow_song_scale")) p.follow_song_scale = v->asBool(false);
        auto proc = std::make_unique<ScaleQuantizerProcessor>(p);
        proc->setEnabled(enabled);
        return proc;
    }
    if (type == "ChordGenerator") {
        ChordParams p;
        if (const auto* v = po.get("quality")) p.quality = static_cast<ChordQuality>(std::clamp(v->asInt(0), 0, 24));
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
        return proc;
    }
    if (type == "ChordProgression") {
        ChordProgressionParams p;
        if (const auto* v = po.get("source")) p.source = static_cast<ProgressionSource>(std::clamp(v->asInt(0), 0, 2));
        if (const auto* v = po.get("trigger_mode")) p.trigger_mode = static_cast<ProgressionTriggerMode>(std::clamp(v->asInt(0), 0, 1));
        if (const auto* v = po.get("preset")) p.preset = static_cast<ProgressionPreset>(std::clamp(v->asInt(0), 0, 19));
        if (const auto* v = po.get("root_key")) p.root_key = static_cast<uint8_t>(std::clamp(v->asInt(0), 0, 11));
        if (const auto* v = po.get("scale")) p.scale = static_cast<ScaleType>(std::clamp(v->asInt(1), 0, 8));
        if (const auto* v = po.get("follow_song_scale")) p.follow_song_scale = v->asBool(true);
        if (const auto* v = po.get("chord_ticks")) p.chord_ticks = std::clamp<Tick>(v->asInt64(kPPQ * 4), kPPQ / 2, kPPQ * 16);
        if (const auto* v = po.get("gate")) p.gate = std::clamp(v->asDouble(0.95), 0.25, 1.0);
        if (const auto* v = po.get("base_octave")) p.base_octave = std::clamp(v->asInt(3), 1, 6);
        if (const auto* v = po.get("velocity")) p.velocity = static_cast<uint8_t>(std::clamp(v->asInt(90), 1, 127));
        if (const auto* v = po.get("markov_length")) p.markov_length = std::clamp(v->asInt(4), 2, 16);
        if (const auto* v = po.get("markov_tension")) p.markov_tension = std::clamp(v->asInt(30), 0, 100);
        if (const auto* v = po.get("random_seed")) p.random_seed = static_cast<uint32_t>(v->asInt64(12345));
        if (const auto* v = po.get("custom_degrees")) p.custom_degrees = v->asString();
        auto proc = std::make_unique<ChordProgressionProcessor>(p);
        proc->setEnabled(enabled);
        return proc;
    }
    if (type == "DrumPattern") {
        DrumPatternParams p;
        if (const auto* v = po.get("source")) p.source = static_cast<DrumSource>(std::clamp(v->asInt(0), 0, 2));
        if (const auto* v = po.get("preset")) p.preset = static_cast<DrumPreset>(std::clamp(v->asInt(0), 0, 11));
        if (const auto* v = po.get("time_feel")) p.time_feel = static_cast<DrumTimeFeel>(std::clamp(v->asInt(0), 0, 3));
        if (const auto* v = po.get("input_mode")) p.input_mode = static_cast<DrumInputMode>(std::clamp(v->asInt(0), 0, 1));
        if (const auto* v = po.get("force_channel_10")) p.force_channel_10 = v->asBool(true);
        if (const auto* v = po.get("kick_density")) p.kick_density = std::clamp(v->asInt(55), 0, 100);
        if (const auto* v = po.get("snare_density")) p.snare_density = std::clamp(v->asInt(55), 0, 100);
        if (const auto* v = po.get("hat_density")) p.hat_density = std::clamp(v->asInt(65), 0, 100);
        if (const auto* v = po.get("ghost_amount")) p.ghost_amount = std::clamp(v->asInt(25), 0, 100);
        if (const auto* v = po.get("fill_every_bars")) p.fill_every_bars = std::clamp(v->asInt(4), 0, 16);
        if (const auto* v = po.get("fill_intensity")) p.fill_intensity = std::clamp(v->asInt(55), 0, 100);
        if (const auto* v = po.get("crash_after_fill")) p.crash_after_fill = v->asBool(true);
        if (const auto* v = po.get("hihat_choke")) p.hihat_choke = v->asBool(true);
        if (const auto* v = po.get("swing_pct")) p.swing_pct = std::clamp(v->asInt(50), 50, 75);
        if (const auto* v = po.get("humanize_ticks")) p.humanize_ticks = std::clamp(v->asInt(0), 0, 40);
        if (const auto* v = po.get("humanize_vel")) p.humanize_vel = std::clamp(v->asInt(6), 0, 30);
        if (const auto* v = po.get("base_velocity")) p.base_velocity = static_cast<uint8_t>(std::clamp(v->asInt(100), 1, 127));
        if (const auto* v = po.get("random_seed")) p.random_seed = static_cast<uint32_t>(v->asInt64(12345));
        if (const auto* v = po.get("crash_pitch")) p.crash_pitch = static_cast<uint8_t>(std::clamp(v->asInt(49), 0, 127));
        if (const auto* v = po.get("tom_hi_pitch")) p.tom_hi_pitch = static_cast<uint8_t>(std::clamp(v->asInt(50), 0, 127));
        if (const auto* v = po.get("tom_mid_pitch")) p.tom_mid_pitch = static_cast<uint8_t>(std::clamp(v->asInt(47), 0, 127));
        if (const auto* v = po.get("tom_low_pitch")) p.tom_low_pitch = static_cast<uint8_t>(std::clamp(v->asInt(45), 0, 127));
        if (const auto* v = po.get("voice_pitches"); v && v->asArray()) {
            const auto& arr = *v->asArray();
            for (size_t i = 0; i < std::min(arr.size(), kNumDrumVoices); ++i) {
                p.voice_pitches[i] = static_cast<uint8_t>(std::clamp(arr[i].asInt(p.voice_pitches[i]), 0, 127));
            }
        }
        if (const auto* v = po.get("voice_muted"); v && v->asArray()) {
            const auto& arr = *v->asArray();
            for (size_t i = 0; i < std::min(arr.size(), kNumDrumVoices); ++i) {
                p.voice_muted[i] = arr[i].asBool(false);
            }
        }
        if (const auto* v = po.get("euclidean"); v && v->asArray()) {
            const auto& arr = *v->asArray();
            for (size_t i = 0; i < std::min(arr.size(), kNumDrumVoices); ++i) {
                if (!arr[i].isObject()) continue;
                if (const auto* sv = arr[i].get("steps")) p.euclidean[i].steps = std::clamp(sv->asInt(16), 2, 32);
                if (const auto* pv = arr[i].get("pulses")) p.euclidean[i].pulses = std::clamp(pv->asInt(0), 0, p.euclidean[i].steps);
                if (const auto* rv = arr[i].get("rotation")) p.euclidean[i].rotation = std::clamp(rv->asInt(0), 0, std::max(0, p.euclidean[i].steps - 1));
            }
        }
        if (const auto* v = po.get("custom_grid"); v && v->asArray()) {
            const auto& arr = *v->asArray();
            for (size_t i = 0; i < std::min(arr.size(), kNumDrumVoices); ++i) {
                if (!arr[i].isString()) continue;
                const std::string row_str = arr[i].asString();
                for (size_t s = 0; s < std::min<size_t>(row_str.size(), 16); ++s) {
                    const char ch = row_str[s];
                    p.custom_grid[i][s] = (ch >= '0' && ch <= '3') ? static_cast<uint8_t>(ch - '0') : 0;
                }
            }
        }
        auto proc = std::make_unique<DrumPatternProcessor>(p);
        proc->setEnabled(enabled);
        return proc;
    }
    if (type == "BasslineGenerator") {
        BasslineParams p;
        if (const auto* v = po.get("source")) p.source = static_cast<BassSource>(std::clamp(v->asInt(0), 0, 1));
        if (const auto* v = po.get("preset")) p.preset = static_cast<BassPreset>(std::clamp(v->asInt(4), 0, 7));
        if (const auto* v = po.get("follow_song_scale")) p.follow_song_scale = v->asBool(true);
        if (const auto* v = po.get("root_key")) p.root_key = static_cast<uint8_t>(std::clamp(v->asInt(0), 0, 11));
        if (const auto* v = po.get("scale")) p.scale = static_cast<ScaleType>(std::clamp(v->asInt(1), 0, 8));
        if (const auto* v = po.get("octave_shift")) p.octave_shift = std::clamp(v->asInt(-1), -3, 2);
        if (const auto* v = po.get("min_pitch")) p.min_pitch = static_cast<uint8_t>(std::clamp(v->asInt(28), 12, 96));
        if (const auto* v = po.get("max_pitch")) p.max_pitch = static_cast<uint8_t>(std::clamp(v->asInt(60), 24, 108));
        if (const auto* v = po.get("density")) p.density = std::clamp(v->asInt(65), 0, 100);
        if (const auto* v = po.get("octave_jump_pct")) p.octave_jump_pct = std::clamp(v->asInt(35), 0, 100);
        if (const auto* v = po.get("approach_pct")) p.approach_pct = std::clamp(v->asInt(55), 0, 100);
        if (const auto* v = po.get("ghost_pct")) p.ghost_pct = std::clamp(v->asInt(25), 0, 100);
        if (const auto* v = po.get("slide_pct")) p.slide_pct = std::clamp(v->asInt(20), 0, 100);
        if (const auto* v = po.get("gate_pct")) p.gate_pct = std::clamp(v->asInt(80), 15, 110);
        if (const auto* v = po.get("swing_pct")) p.swing_pct = std::clamp(v->asInt(50), 50, 75);
        if (const auto* v = po.get("base_velocity")) p.base_velocity = static_cast<uint8_t>(std::clamp(v->asInt(100), 1, 127));
        if (const auto* v = po.get("accent_boost")) p.accent_boost = std::clamp(v->asInt(22), 0, 40);
        if (const auto* v = po.get("random_seed")) p.random_seed = static_cast<uint32_t>(v->asInt64(12345));
        if (const auto* v = po.get("custom_modes"); v && v->isString()) {
            const std::string s = v->asString();
            for (size_t i = 0; i < std::min<size_t>(s.size(), 16); ++i) {
                p.custom_modes[i] = (s[i] >= '0' && s[i] <= '4') ? static_cast<uint8_t>(s[i] - '0') : 0;
            }
        }
        if (const auto* v = po.get("custom_roles"); v && v->isString()) {
            const std::string s = v->asString();
            for (size_t i = 0; i < std::min<size_t>(s.size(), 16); ++i) {
                p.custom_roles[i] = (s[i] >= '0' && s[i] <= '5') ? static_cast<uint8_t>(s[i] - '0') : 0;
            }
        }
        auto proc = std::make_unique<BasslineProcessor>(p);
        proc->setEnabled(enabled);
        return proc;
    }
    if (type == "RhythmComp") {
        RhythmCompParams p;
        if (const auto* v = po.get("source")) p.source = static_cast<RhythmSource>(std::clamp(v->asInt(0), 0, 1));
        if (const auto* v = po.get("preset")) p.preset = static_cast<RhythmPreset>(std::clamp(v->asInt(2), 0, 7));
        if (const auto* v = po.get("time_feel")) p.time_feel = static_cast<RhythmTimeFeel>(std::clamp(v->asInt(0), 0, 2));
        if (const auto* v = po.get("voicing_split")) p.voicing_split = static_cast<RhythmVoicingSplit>(std::clamp(v->asInt(0), 0, 2));
        if (const auto* v = po.get("density")) p.density = std::clamp(v->asInt(65), 0, 100);
        if (const auto* v = po.get("gate_pct")) p.gate_pct = std::clamp(v->asInt(70), 15, 100);
        if (const auto* v = po.get("ghost_vel_pct")) p.ghost_vel_pct = std::clamp(v->asInt(42), 20, 70);
        if (const auto* v = po.get("accent_boost")) p.accent_boost = std::clamp(v->asInt(22), 0, 40);
        if (const auto* v = po.get("strum_mode")) p.strum_mode = static_cast<RhythmStrumMode>(std::clamp(v->asInt(0), 0, 3));
        if (const auto* v = po.get("strum_ticks")) p.strum_ticks = std::clamp<Tick>(v->asInt64(0), 0, 120);
        if (const auto* v = po.get("swing_pct")) p.swing_pct = std::clamp(v->asInt(50), 50, 75);
        if (const auto* v = po.get("random_seed")) p.random_seed = static_cast<uint32_t>(v->asInt64(12345));
        if (const auto* v = po.get("custom_steps"); v && v->isString()) {
            const std::string s = v->asString();
            for (size_t i = 0; i < std::min<size_t>(s.size(), 16); ++i) {
                p.custom_steps[i] = (s[i] >= '0' && s[i] <= '4') ? static_cast<uint8_t>(s[i] - '0') : 0;
            }
        }
        auto proc = std::make_unique<RhythmCompProcessor>(p);
        proc->setEnabled(enabled);
        return proc;
    }
    if (type == "GrooveHumanizer") {
        GrooveHumanizerParams p;
        if (const auto* v = po.get("swing_grid")) p.swing_grid = static_cast<GrooveSwingGrid>(std::clamp(v->asInt(0), 0, 1));
        if (const auto* v = po.get("swing_pct")) p.swing_pct = std::clamp(v->asInt(54), 50, 75);
        if (const auto* v = po.get("pocket_ticks")) p.pocket_ticks = std::clamp(v->asInt(0), 0, 40);
        if (const auto* v = po.get("accent_preset")) p.accent_preset = static_cast<GrooveAccentPreset>(std::clamp(v->asInt(0), 0, 4));
        if (const auto* v = po.get("accent_depth")) p.accent_depth = std::clamp(v->asInt(50), 0, 100);
        if (const auto* v = po.get("humanize_ticks")) p.humanize_ticks = std::clamp(v->asInt(6), 0, 30);
        if (const auto* v = po.get("humanize_vel")) p.humanize_vel = std::clamp(v->asInt(6), 0, 25);
        if (const auto* v = po.get("preserve_chords")) p.preserve_chords = v->asBool(true);
        if (const auto* v = po.get("random_seed")) p.random_seed = static_cast<uint32_t>(v->asInt64(12345));
        auto proc = std::make_unique<GrooveHumanizerProcessor>(p);
        proc->setEnabled(enabled);
        return proc;
    }
    if (type == "MidiModulator") {
        MidiModulatorParams p;
        if (const auto* v = po.get("cc_number")) p.cc_number = static_cast<uint8_t>(std::clamp(v->asInt(74), 0, 127));
        if (const auto* v = po.get("waveform")) p.waveform = static_cast<ModWaveform>(std::clamp(v->asInt(0), 0, 6));
        if (const auto* v = po.get("trigger_mode")) p.trigger_mode = static_cast<ModTriggerMode>(std::clamp(v->asInt(0), 0, 1));
        if (const auto* v = po.get("rate_ticks")) p.rate_ticks = std::clamp<Tick>(v->asInt64(kPPQ), kPPQ / 4, kPPQ * 16);
        if (const auto* v = po.get("min_val")) p.min_val = static_cast<uint8_t>(std::clamp(v->asInt(20), 0, 127));
        if (const auto* v = po.get("max_val")) p.max_val = static_cast<uint8_t>(std::clamp(v->asInt(127), 0, 127));
        if (const auto* v = po.get("curve_shape")) p.curve_shape = std::clamp(v->asInt(45), -100, 100);
        if (const auto* v = po.get("phase_deg")) p.phase_deg = v->asInt(0);
        if (const auto* v = po.get("resolution_ticks")) p.resolution_ticks = std::clamp<Tick>(v->asInt64(kPPQ / 8), kPPQ / 16, kPPQ / 4);
        if (const auto* v = po.get("min_delta")) p.min_delta = std::clamp(v->asInt(2), 1, 16);
        if (const auto* v = po.get("step_values"); v && v->asArray()) {
            const auto& arr = *v->asArray();
            for (size_t i = 0; i < std::min<size_t>(arr.size(), 16); ++i) {
                p.step_values[i] = static_cast<uint8_t>(std::clamp(arr[i].asInt(p.step_values[i]), 0, 127));
            }
        }
        auto proc = std::make_unique<MidiModulatorProcessor>(p);
        proc->setEnabled(enabled);
        return proc;
    }
    if (type == "MidiNoteEcho") {
        MidiNoteEchoParams p;
        if (const auto* v = po.get("delay_ticks")) p.delay_ticks = std::clamp<Tick>(v->asInt64((kPPQ * 3) / 4), 120, kPPQ * 4);
        if (const auto* v = po.get("repeats")) p.repeats = std::clamp(v->asInt(3), 1, 8);
        if (const auto* v = po.get("vel_decay_pct")) p.vel_decay_pct = std::clamp(v->asInt(68), 20, 95);
        if (const auto* v = po.get("gate_scale_pct")) p.gate_scale_pct = std::clamp(v->asInt(85), 30, 120);
        if (const auto* v = po.get("pitch_step")) p.pitch_step = std::clamp(v->asInt(0), -12, 12);
        if (const auto* v = po.get("quantize_to_scale")) p.quantize_to_scale = v->asBool(true);
        if (const auto* v = po.get("follow_song_scale")) p.follow_song_scale = v->asBool(true);
        if (const auto* v = po.get("root_key")) p.root_key = static_cast<uint8_t>(std::clamp(v->asInt(0), 0, 11));
        if (const auto* v = po.get("scale")) p.scale = static_cast<ScaleType>(std::clamp(v->asInt(1), 0, 8));
        if (const auto* v = po.get("dry_through")) p.dry_through = v->asBool(true);
        if (const auto* v = po.get("probability_pct")) p.probability_pct = std::clamp(v->asInt(100), 10, 100);
        if (const auto* v = po.get("swing_pct")) p.swing_pct = std::clamp(v->asInt(50), 50, 75);
        if (const auto* v = po.get("random_seed")) p.random_seed = static_cast<uint32_t>(v->asInt64(12345));
        auto proc = std::make_unique<MidiNoteEchoProcessor>(p);
        proc->setEnabled(enabled);
        return proc;
    }
    if (type == "ChordVariation") {
        ChordVariationParams p;
        if (const auto* v = po.get("style")) p.style = static_cast<VoicingStyle>(std::clamp(v->asInt(2), 0, 10));
        if (const auto* v = po.get("voice_leading")) p.voice_leading = static_cast<VoiceLeadingMode>(std::clamp(v->asInt(0), 0, 2));
        if (const auto* v = po.get("variation_mode")) p.variation_mode = static_cast<VariationMode>(std::clamp(v->asInt(0), 0, 2));
        if (const auto* v = po.get("inversion_offset")) p.inversion_offset = std::clamp(v->asInt(0), -3, 3);
        if (const auto* v = po.get("min_pitch")) p.min_pitch = static_cast<uint8_t>(std::clamp(v->asInt(48), 0, 127));
        if (const auto* v = po.get("max_pitch")) p.max_pitch = static_cast<uint8_t>(std::clamp(v->asInt(79), 0, 127));
        if (const auto* v = po.get("guitar_min_fret")) p.guitar_min_fret = std::clamp(v->asInt(0), 0, 15);
        if (const auto* v = po.get("guitar_max_fret")) p.guitar_max_fret = std::clamp(v->asInt(5), 3, 20);
        if (const auto* v = po.get("cluster_window_ticks")) p.cluster_window_ticks = std::clamp<Tick>(v->asInt64(10), 0, 60);
        if (const auto* v = po.get("strum_ticks")) p.strum_ticks = std::clamp<Tick>(v->asInt64(0), 0, 240);
        if (const auto* v = po.get("strum_down")) p.strum_down = v->asBool(false);
        if (const auto* v = po.get("random_seed")) p.random_seed = static_cast<uint32_t>(v->asInt64(12345));
        auto proc = std::make_unique<ChordVariationProcessor>(p);
        proc->setEnabled(enabled);
        return proc;
    }
    if (type == "ChordOptimizer") {
        ChordOptimizerParams p;
        if (const auto* v = po.get("preset")) p.preset = static_cast<ChordOptPreset>(std::clamp(v->asInt(0), 0, 5));
        if (const auto* v = po.get("voicing_pool")) p.voicing_pool = static_cast<ChordOptVoicingPool>(std::clamp(v->asInt(0), 0, 4));
        if (const auto* v = po.get("bass_strategy")) p.bass_strategy = static_cast<ChordOptBassStrategy>(std::clamp(v->asInt(0), 0, 2));
        if (const auto* v = po.get("min_pitch")) p.min_pitch = static_cast<uint8_t>(std::clamp(v->asInt(48), 0, 127));
        if (const auto* v = po.get("max_pitch")) p.max_pitch = static_cast<uint8_t>(std::clamp(v->asInt(79), 0, 127));
        if (const auto* v = po.get("target_center")) p.target_center = static_cast<uint8_t>(std::clamp(v->asInt(60), 24, 108));
        if (const auto* v = po.get("openness_pct")) p.openness_pct = std::clamp(v->asInt(50), 0, 100);
        if (const auto* v = po.get("common_tone_weight_pct")) p.common_tone_weight_pct = std::clamp(v->asInt(70), 0, 100);
        if (const auto* v = po.get("top_contour")) p.top_contour = static_cast<ChordOptTopContour>(std::clamp(v->asInt(0), 0, 3));
        if (const auto* v = po.get("loop_aware")) p.loop_aware = v->asBool(true);
        if (const auto* v = po.get("low_interval_guard")) p.low_interval_guard = v->asBool(true);
        if (const auto* v = po.get("keep_top_melody")) p.keep_top_melody = v->asBool(false);
        if (const auto* v = po.get("cluster_window_ticks")) p.cluster_window_ticks = std::clamp<Tick>(v->asInt64(20), 0, 60);
        auto proc = std::make_unique<ChordOptimizerProcessor>(p);
        proc->setEnabled(enabled);
        return proc;
    }
    if (type == "Arpeggiator") {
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
        return proc;
    }
    return nullptr;
}

}  // namespace

std::string ProjectSerializer::toJsonString(const Song& song) {
    JsonObject root;
    root["format_version"] = kFormatVersion;
    root["bpm"] = song.bpm;
    root["root_key"] = static_cast<int>(song.root_key);
    root["scale"] = static_cast<int>(song.scale);
    root["global_volume_mode"] =
        (song.global_volume_mode == GlobalVolumeMode::CC7Volume) ? "cc7" : "cc11";

    JsonArray tempo_nodes_arr;
    tempo_nodes_arr.reserve(song.tempo_nodes.size());
    for (const auto& tn : song.tempo_nodes) {
        JsonObject tno;
        tno["tick"] = static_cast<int64_t>(tn.tick);
        tno["bpm"] = std::isfinite(tn.bpm) ? std::clamp(tn.bpm, 20.0, 400.0) : song.bpm;
        tno["out_bpm"] = (std::isfinite(tn.out_bpm) && tn.out_bpm >= 20.0)
                             ? std::clamp(tn.out_bpm, 20.0, 400.0)
                             : -1.0;
        tno["tension"] = std::isfinite(tn.curve_tension)
                             ? std::clamp(tn.curve_tension, -1.0, 1.0)
                             : 0.0;
        tno["step_hold"] = tn.step_hold;
        tempo_nodes_arr.emplace_back(std::move(tno));
    }
    root["tempo_nodes"] = std::move(tempo_nodes_arr);

    const auto exported_tempos = song.tempo_nodes.empty()
                                     ? song.tempo_events
                                     : song.compileTempoEvents();
    JsonArray tempo_arr;
    tempo_arr.reserve(exported_tempos.size());
    for (const auto& te : exported_tempos) {
        JsonObject teo;
        teo["tick"] = static_cast<int64_t>(te.tick);
        teo["bpm"] = std::isfinite(te.bpm) ? std::clamp(te.bpm, 20.0, 400.0) : song.bpm;
        tempo_arr.emplace_back(std::move(teo));
    }
    root["tempo_events"] = std::move(tempo_arr);

    JsonArray gv_arr;
    gv_arr.reserve(song.global_volume_events.size());
    for (const auto& ge : song.global_volume_events) {
        JsonObject geo;
        geo["tick"] = static_cast<int64_t>(ge.tick);
        geo["percent"] = static_cast<int>(std::min<int>(ge.percent, 100));
        gv_arr.emplace_back(std::move(geo));
    }
    root["global_volume_events"] = std::move(gv_arr);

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
        to["lane_count"] = static_cast<int>(std::max<uint8_t>(1, tr.lane_count));
        to["lane_mute_mask"] = static_cast<int>(tr.lane_mute_mask);
        to["initial_volume"] = static_cast<int>(tr.initial_volume);
        to["initial_pan"] = static_cast<int>(tr.initial_pan);
        tracks_arr.emplace_back(std::move(to));
    }
    root["tracks"] = std::move(tracks_arr);

    // Blocks (deterministic JSON output following block_order, then sorted fallback)
    std::vector<std::string> block_ids;
    block_ids.reserve(song.blocks.size());
    for (const auto& id : song.block_order) {
        if (song.blocks.find(id) != song.blocks.end() &&
            std::find(block_ids.begin(), block_ids.end(), id) == block_ids.end()) {
            block_ids.push_back(id);
        }
    }
    std::vector<std::string> missing_ids;
    for (const auto& [id, _] : song.blocks) {
        if (std::find(block_ids.begin(), block_ids.end(), id) == block_ids.end()) {
            missing_ids.push_back(id);
        }
    }
    std::sort(missing_ids.begin(), missing_ids.end());
    block_ids.insert(block_ids.end(), missing_ids.begin(), missing_ids.end());

    JsonArray block_order_arr;
    block_order_arr.reserve(block_ids.size());
    for (const auto& bid : block_ids) {
        block_order_arr.push_back(bid);
    }
    root["block_order"] = std::move(block_order_arr);

    JsonArray blocks_arr;
    blocks_arr.reserve(block_ids.size());
    for (const auto& bid : block_ids) {
        const auto& blk = song.blocks.at(bid);
        JsonObject bo;
        bo["id"] = blk.id;
        bo["name"] = blk.name;
        if (!blk.description.empty()) {
            bo["description"] = blk.description;
        }
        if (!blk.tags.empty()) {
            JsonArray tags_arr;
            tags_arr.reserve(blk.tags.size());
            for (const auto& t : blk.tags) {
                if (!t.empty()) {
                    tags_arr.push_back(t);
                }
            }
            if (!tags_arr.empty()) {
                bo["tags"] = std::move(tags_arr);
            }
        }
        bo["default_channel"] = static_cast<int>(blk.default_channel);
        bo["length_ticks"] = static_cast<int64_t>(blk.length_ticks);
        bo["lpb"] = blk.lpb();
        bo["is_melody"] = blk.is_melody;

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
            notes_arr.emplace_back(std::move(no));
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
            cc_arr.emplace_back(std::move(co));
        }
        bo["cc_events"] = std::move(cc_arr);

        JsonArray pb_arr;
        pb_arr.reserve(blk.pitchBendEvents().size());
        for (const auto& pb : blk.pitchBendEvents()) {
            JsonObject pbo;
            pbo["tick"] = static_cast<int64_t>(pb.tick);
            pbo["channel"] = static_cast<int>(pb.channel);
            pbo["value"] = static_cast<int>(pb.value);
            pb_arr.emplace_back(std::move(pbo));
        }
        bo["pitch_bend_events"] = std::move(pb_arr);

        if (!blk.bankProgramEvents().empty()) {
            JsonArray bpc_arr;
            bpc_arr.reserve(blk.bankProgramEvents().size());
            for (const auto& bpc : blk.bankProgramEvents()) {
                JsonObject bpco;
                bpco["tick"] = static_cast<int64_t>(bpc.tick);
                bpco["channel"] = static_cast<int>(bpc.channel);
                bpco["bank_msb"] = static_cast<int>(bpc.bank_msb);
                bpco["bank_lsb"] = static_cast<int>(bpc.bank_lsb);
                bpco["program"] = static_cast<int>(bpc.program);
                bpc_arr.emplace_back(std::move(bpco));
            }
            bo["bank_program_events"] = std::move(bpc_arr);
        }

        JsonArray proc_arr;
        const auto& chain = blk.processors();
        for (size_t i = 0; i < chain.size(); ++i) {
            const IMidiProcessor* proc = chain.stage(i);
            if (!proc) continue;
            JsonObject po;
            std::string type;
            if (!writeProcessorParams(*proc, type, po)) {
                continue;
            }
            po["type"] = std::move(type);
            po["enabled"] = proc->isEnabled();
            writeCcBindings(*proc, po);
            proc_arr.emplace_back(std::move(po));
        }
        bo["processors"] = std::move(proc_arr);

        blocks_arr.emplace_back(std::move(bo));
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
        steps_arr.emplace_back(std::move(so));
    }
    root["steps"] = std::move(steps_arr);

    root["loop_range_enabled"] = song.loop_range_enabled;
    root["loop_start_tick"] = static_cast<int64_t>(song.loop_start_tick);
    root["loop_end_tick"] = static_cast<int64_t>(song.loop_end_tick);

    // Free-placement Clips (always emit array so an explicitly empty timeline isn't resurrected from steps)
    JsonArray clips_arr;
    clips_arr.reserve(song.clips.size());
    for (const auto& clip : song.clips) {
        JsonObject co;
        co["id"] = static_cast<int64_t>(clip.id);
        co["track"] = static_cast<int>(clip.track);
        co["lane"] = static_cast<int>(clip.lane);
        co["block_id"] = clip.block_id;
        co["start_tick"] = static_cast<int64_t>(clip.start_tick);
        co["length_ticks"] = static_cast<int64_t>(clip.length_ticks);
        clips_arr.emplace_back(std::move(co));
    }
    root["clips"] = std::move(clips_arr);

    // Merged Markers / Vertical Divider Lines
    JsonArray markers_arr;
    markers_arr.reserve(song.markers.size());
    for (const auto& m : song.markers) {
        JsonObject mo;
        mo["id"] = static_cast<int64_t>(m.id);
        mo["tick"] = static_cast<int64_t>(m.tick);
        mo["name"] = m.name;
        mo["color_rgb"] = static_cast<int64_t>(m.color_rgb & 0xFFFFFFu);
        mo["show_vertical_line"] = m.show_vertical_line;
        markers_arr.emplace_back(std::move(mo));
    }
    root["markers"] = std::move(markers_arr);

    // Embedded startup SysEx batch (e.g. hybridsynths transactional .syx)
    root["auto_send_startup_sysex"] = song.auto_send_startup_sysex;
    root["sysex_pacing_ms"] = song.sysex_pacing_ms;
    JsonArray syx_arr;
    const auto& syx_list = song.startupSysEx();
    syx_arr.reserve(syx_list.size());
    for (const auto& pkt : syx_list) {
        if (pkt.size() >= 2 && pkt.front() == 0xF0 && pkt.back() == 0xF7) {
            syx_arr.push_back(formatSysExHex(pkt));
        }
    }
    root["startup_sysex"] = std::move(syx_arr);

    // HybridSynths full state JSON object (Format F1)
    if (song.hasHybridSynthsState()) {
        JsonParser parser(song.hybridSynthsStateJson());
        JsonValue hs_val;
        std::string parse_err;
        if (parser.parse(hs_val, &parse_err) && hs_val.isObject()) {
            root["hybridsynths_state"] = std::move(hs_val);
        }
    }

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
    if (const auto* v = root_val.get("global_volume_mode")) {
        const std::string m = v->asString("cc11");
        song.global_volume_mode =
            (m == "cc7") ? GlobalVolumeMode::CC7Volume : GlobalVolumeMode::CC11Expression;
    }
    bool loaded_tempo_nodes = false;
    if (const auto* v = root_val.get("tempo_nodes"); v && v->asArray() && !v->asArray()->empty()) {
        for (const auto& tno : *v->asArray()) {
            if (!tno.isObject()) continue;
            TempoNode n;
            n.tick = std::max<Tick>(0, tno.get("tick") ? tno.get("tick")->asInt64(0) : 0);
            n.bpm = tno.get("bpm") ? tno.get("bpm")->asDouble(song.bpm) : song.bpm;
            n.out_bpm = tno.get("out_bpm") ? tno.get("out_bpm")->asDouble(-1.0) : -1.0;
            n.curve_tension = tno.get("tension") ? tno.get("tension")->asDouble(0.0) : 0.0;
            n.step_hold = tno.get("step_hold") ? tno.get("step_hold")->asBool(false) : false;
            song.upsertTempoNode(n);
        }
        loaded_tempo_nodes = !song.tempo_nodes.empty();
    }
    if (!loaded_tempo_nodes) {
        if (const auto* v = root_val.get("tempo_events"); v && v->asArray()) {
            for (const auto& teo : *v->asArray()) {
                if (!teo.isObject()) continue;
                const Tick t = std::max<Tick>(0, teo.get("tick") ? teo.get("tick")->asInt64(0) : 0);
                const double b = teo.get("bpm") ? teo.get("bpm")->asDouble(song.bpm) : song.bpm;
                if (std::isfinite(b)) {
                    song.setTempoEvent(t, b);
                }
            }
        }
    }
    if (const auto* v = root_val.get("global_volume_events"); v && v->asArray()) {
        for (const auto& geo : *v->asArray()) {
            if (!geo.isObject()) continue;
            const Tick t = std::max<Tick>(0, geo.get("tick") ? geo.get("tick")->asInt64(0) : 0);
            const int pct = geo.get("percent") ? geo.get("percent")->asInt(100) : 100;
            song.setGlobalVolumeEvent(t, static_cast<uint8_t>(std::clamp(pct, 0, 100)));
        }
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
                if (const auto* v = to.get("lane_count")) tr.lane_count = static_cast<uint8_t>(std::clamp(v->asInt(1), 1, static_cast<int>(kMaxLanesPerTrack)));
                if (const auto* v = to.get("lane_mute_mask")) tr.lane_mute_mask = static_cast<uint8_t>(v->asInt(0) & 0xFF);
                if (const auto* v = to.get("initial_volume")) tr.initial_volume = static_cast<int8_t>(std::clamp(v->asInt(-1), -1, 127));
                if (const auto* v = to.get("initial_pan")) tr.initial_pan = static_cast<int8_t>(std::clamp(v->asInt(-1), -1, 127));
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
                if (const auto* v = bo.get("description")) {
                    blk.description = v->asString();
                }
                if (const auto* tv = bo.get("tags"); tv && tv->asArray()) {
                    auto toLowerAscii = [](const std::string& s) {
                        std::string out = s;
                        for (char& c : out) {
                            if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
                        }
                        return out;
                    };
                    std::vector<std::string> seen_lower;
                    for (const auto& item : *tv->asArray()) {
                        if (!item.isString()) continue;
                        std::string raw = item.asString();
                        const size_t first = raw.find_first_not_of(" \t\r\n");
                        if (first == std::string::npos) continue;
                        const size_t last = raw.find_last_not_of(" \t\r\n");
                        raw = raw.substr(first, last - first + 1);
                        while (!raw.empty() && raw.front() == '#') {
                            raw.erase(raw.begin());
                        }
                        if (raw.empty()) continue;
                        const std::string low = toLowerAscii(raw);
                        if (std::find(seen_lower.begin(), seen_lower.end(), low) == seen_lower.end()) {
                            seen_lower.push_back(low);
                            blk.tags.push_back(std::move(raw));
                        }
                    }
                }
                if (const auto* v = bo.get("is_melody")) {
                    blk.is_melody = v->asBool(false);
                }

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

                if (const auto* pbs_v = bo.get("pitch_bend_events")) {
                    if (const auto* pbarr = pbs_v->asArray()) {
                        for (const auto& pbo : *pbarr) {
                            if (!pbo.isObject()) continue;
                            PitchBendEvent pb;
                            pb.tick = std::max<Tick>(0, pbo.get("tick") ? pbo.get("tick")->asInt64(0) : 0);
                            pb.channel = static_cast<uint8_t>(std::clamp(pbo.get("channel") ? pbo.get("channel")->asInt(ch) : static_cast<int>(ch), 0, 15));
                            pb.value = static_cast<int16_t>(std::clamp(pbo.get("value") ? pbo.get("value")->asInt(0) : 0, -8192, 8191));
                            blk.pitchBendEventsMutable().push_back(pb);
                        }
                    }
                }

                if (const auto* bpcs_v = bo.get("bank_program_events")) {
                    if (const auto* bpcarr = bpcs_v->asArray()) {
                        for (const auto& bpco : *bpcarr) {
                            if (!bpco.isObject()) continue;
                            BankProgramEvent bpc;
                            bpc.tick = std::max<Tick>(0, bpco.get("tick") ? bpco.get("tick")->asInt64(0) : 0);
                            bpc.channel = static_cast<uint8_t>(std::clamp(bpco.get("channel") ? bpco.get("channel")->asInt(ch) : static_cast<int>(ch), 0, 15));
                            bpc.bank_msb = static_cast<int16_t>(std::clamp(bpco.get("bank_msb") ? bpco.get("bank_msb")->asInt(-1) : -1, -1, 127));
                            bpc.bank_lsb = static_cast<int16_t>(std::clamp(bpco.get("bank_lsb") ? bpco.get("bank_lsb")->asInt(-1) : -1, -1, 127));
                            bpc.program = static_cast<uint8_t>(std::clamp(bpco.get("program") ? bpco.get("program")->asInt(0) : 0, 0, 127));
                            blk.bankProgramEventsMutable().push_back(bpc);
                        }
                    }
                }

                if (const auto* procs_v = bo.get("processors")) {
                    if (const auto* parr = procs_v->asArray()) {
                        for (const auto& po : *parr) {
                            if (!po.isObject()) continue;
                            const std::string type = po.get("type") ? po.get("type")->asString() : "";
                            const bool enabled = po.get("enabled") ? po.get("enabled")->asBool(true) : true;
                            if (auto proc = createProcessorFromParams(type, enabled, po)) {
                                readCcBindings(po, *proc);
                                blk.processors().add(std::move(proc));
                            }
                        }
                    }
                }
            }
        }
    }

    // Restore explicit Clip Library block_order if present, then reconcile against loaded blocks.
    if (const auto* bo_v = root_val.get("block_order")) {
        if (const auto* bo_arr = bo_v->asArray()) {
            song.block_order.clear();
            song.block_order.reserve(bo_arr->size());
            for (const auto& item : *bo_arr) {
                if (item.isString()) {
                    song.block_order.push_back(item.asString());
                }
            }
        }
    }
    song.ensureBlockOrderConsistent();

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

    if (const auto* v = root_val.get("loop_range_enabled")) {
        song.loop_range_enabled = v->asBool(false);
    }
    if (const auto* v = root_val.get("loop_start_tick")) {
        song.loop_start_tick = std::max<Tick>(0, v->asInt64(0));
    }
    if (const auto* v = root_val.get("loop_end_tick")) {
        song.loop_end_tick = std::max<Tick>(0, v->asInt64(kPPQ * 4 * 4));
    }

    if (const auto* clips_v = root_val.get("clips")) {
        if (const auto* carr = clips_v->asArray()) {
            for (const auto& co : *carr) {
                if (!co.isObject()) continue;
                TrackClip clip;
                clip.id = static_cast<uint64_t>(std::max<int64_t>(0, co.get("id") ? co.get("id")->asInt64(0) : 0));
                clip.track = static_cast<uint8_t>(std::clamp(co.get("track") ? co.get("track")->asInt(0) : 0, 0, 15));
                clip.lane = static_cast<uint8_t>(std::clamp(co.get("lane") ? co.get("lane")->asInt(0) : 0, 0, static_cast<int>(kMaxLanesPerTrack - 1)));
                clip.block_id = co.get("block_id") ? co.get("block_id")->asString() : "";
                clip.start_tick = std::max<Tick>(0, co.get("start_tick") ? co.get("start_tick")->asInt64(0) : 0);
                clip.length_ticks = std::max<Tick>(0, co.get("length_ticks") ? co.get("length_ticks")->asInt64(0) : 0);
                if (!clip.block_id.empty()) {
                    song.insertClipWithId(clip);
                }
            }
        }
    }

    // Migrate legacy step-based projects ONLY when "clips" field is absent.
    if (!root_val.get("clips") && song.clips.empty() && !song.steps.empty()) {
        song.syncClipsFromSteps();
    }

    if (const auto* mv = root_val.get("markers")) {
        if (const auto* marr = mv->asArray()) {
            for (const auto& item : *marr) {
                if (!item.isObject()) continue;
                TimelineMarker m;
                if (const auto* v = item.get("id")) m.id = static_cast<uint64_t>(std::max<int64_t>(0, v->asInt64(0)));
                if (const auto* v = item.get("tick")) m.tick = std::max<Tick>(0, v->asInt64(0));
                if (const auto* v = item.get("name")) m.name = v->asString("");
                if (const auto* v = item.get("color_rgb")) {
                    m.color_rgb = static_cast<uint32_t>(std::clamp<int64_t>(v->asInt64(0), 0, 0xFFFFFF));
                }
                if (const auto* v = item.get("show_vertical_line")) m.show_vertical_line = v->asBool(true);
                song.markers.push_back(std::move(m));
            }
            song.normalizeMarkers();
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
            Song::SysExPacketList pkts;
            pkts.reserve(sarr->size());
            for (const auto& item : *sarr) {
                if (!item.isString()) continue;
                std::vector<uint8_t> pkt;
                if (parseSysExHex(item.asString(), pkt)) {
                    pkts.push_back(std::move(pkt));
                }
            }
            song.setStartupSysEx(std::move(pkts));
        }
    }

    if (const auto* hs_v = root_val.get("hybridsynths_state"); hs_v && hs_v->isObject()) {
        std::ostringstream hs_oss;
        writeCompactJson(hs_oss, *hs_v);
        song.setHybridSynthsStateJson(hs_oss.str());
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
    static constexpr uintmax_t kMaxProjectFileBytes = 64u * 1024u * 1024u;
    std::error_code ec;
    if (!std::filesystem::is_regular_file(path, ec)) {
        if (error_out) *error_out = "Project path is not a regular file: " + path;
        return false;
    }
    const uintmax_t fsize = std::filesystem::file_size(path, ec);
    if (ec || fsize > kMaxProjectFileBytes) {
        if (error_out) *error_out = "Project file exceeds size limit: " + path;
        return false;
    }
    std::ifstream ifs(path);
    if (!ifs.is_open()) {
        if (error_out) *error_out = "Failed to open project file for reading: " + path;
        return false;
    }
    std::ostringstream oss;
    oss << ifs.rdbuf();
    if (ifs.bad()) {
        if (error_out) *error_out = "Failed reading project file: " + path;
        return false;
    }
    return fromJsonString(oss.str(), out_song, error_out);
}

std::string ProjectSerializer::toFxPresetJsonString(const FxPresetData& preset) {
    JsonObject root;
    root["schema"] = std::string(FxPresetData::kSchemaId);
    root["schema_version"] = FxPresetData::kSchemaVersion;
    root["min_app_version"] = std::string("0.1.0");

    JsonObject meta;
    meta["name"] = preset.name;
    meta["category"] = preset.category;
    meta["author"] = preset.author;
    meta["description"] = preset.description;
    JsonArray tags_arr;
    for (const auto& t : preset.tags) {
        if (!t.empty()) tags_arr.push_back(t);
    }
    meta["tags"] = std::move(tags_arr);
    meta["created_at"] = preset.created_at.empty() ? currentIsoTimestampUtc() : preset.created_at;
    root["metadata"] = std::move(meta);

    JsonObject defs;
    defs["recommended_bars"] = std::clamp(preset.recommended_bars, 1, 64);
    defs["recommended_lpb"] = std::clamp(preset.recommended_lpb, 1, 16);
    defs["recommended_channel"] = std::clamp(preset.recommended_channel, 1, 16);
    root["defaults"] = std::move(defs);

    JsonArray proc_arr;
    for (size_t i = 0; i < preset.processors.size(); ++i) {
        const IMidiProcessor* proc = preset.processors.stage(i);
        if (!proc) continue;
        JsonObject params;
        std::string type;
        if (!writeProcessorParams(*proc, type, params)) {
            continue;
        }
        JsonObject po;
        po["type"] = std::move(type);
        po["version"] = 1;
        po["enabled"] = proc->isEnabled();
        writeCcBindings(*proc, po);
        po["params"] = std::move(params);
        proc_arr.emplace_back(std::move(po));
    }
    root["processors"] = std::move(proc_arr);
    root["extensions"] = JsonObject{};

    std::ostringstream oss;
    writeJson(oss, JsonValue(std::move(root)), 0);
    oss << "\n";
    return oss.str();
}

bool ProjectSerializer::fromFxPresetJsonString(const std::string& json_text,
                                               FxPresetData& out_preset,
                                               std::string* error_out,
                                               std::vector<std::string>* skipped_types_out) {
    JsonParser parser(json_text);
    JsonValue root_val;
    std::string parse_err;
    if (!parser.parse(root_val, &parse_err)) {
        if (error_out) *error_out = parse_err;
        return false;
    }
    if (!root_val.isObject()) {
        if (error_out) *error_out = "FX preset JSON root must be an object";
        return false;
    }

    const auto* procs_v = root_val.get("processors");
    if (!procs_v || !procs_v->asArray()) {
        if (error_out) *error_out = "FX preset JSON missing 'processors' array";
        return false;
    }

    FxPresetData parsed;
    if (const auto* meta = root_val.get("metadata"); meta && meta->isObject()) {
        if (const auto* v = meta->get("name")) parsed.name = v->asString();
        if (const auto* v = meta->get("category")) parsed.category = v->asString();
        if (const auto* v = meta->get("author")) parsed.author = v->asString();
        if (const auto* v = meta->get("description")) parsed.description = v->asString();
        if (const auto* v = meta->get("created_at")) parsed.created_at = v->asString();
        if (const auto* v = meta->get("tags"); v && v->asArray()) {
            for (const auto& t : *v->asArray()) {
                if (t.isString() && !t.asString().empty()) {
                    parsed.tags.push_back(t.asString());
                }
            }
        }
    } else {
        if (const auto* v = root_val.get("name")) parsed.name = v->asString();
        if (const auto* v = root_val.get("category")) parsed.category = v->asString();
    }

    if (const auto* defs = root_val.get("defaults"); defs && defs->isObject()) {
        if (const auto* v = defs->get("recommended_bars")) {
            parsed.recommended_bars = std::clamp(v->asInt(4), 1, 64);
        }
        if (const auto* v = defs->get("recommended_lpb")) {
            parsed.recommended_lpb = std::clamp(v->asInt(4), 1, 16);
        }
        if (const auto* v = defs->get("recommended_channel")) {
            parsed.recommended_channel = std::clamp(v->asInt(1), 1, 16);
        }
    }

    if (skipped_types_out) {
        skipped_types_out->clear();
    }
    for (const auto& po : *procs_v->asArray()) {
        if (!po.isObject()) continue;
        const std::string type = po.get("type") ? po.get("type")->asString() : "";
        if (type.empty()) continue;
        const bool enabled = po.get("enabled") ? po.get("enabled")->asBool(true) : true;
        const JsonValue* params_node = po.get("params");
        const JsonValue& source_node = (params_node && params_node->isObject()) ? *params_node : po;
        if (auto proc = createProcessorFromParams(type, enabled, source_node)) {
            readCcBindings(po, *proc);
            if (params_node && params_node->isObject()) {
                readCcBindings(*params_node, *proc);
            }
            parsed.processors.add(std::move(proc));
        } else if (skipped_types_out) {
            skipped_types_out->push_back(type);
        }
    }

    out_preset = std::move(parsed);
    return true;
}

bool ProjectSerializer::saveFxPresetToFile(const std::string& path,
                                           const FxPresetData& preset,
                                           std::string* error_out) {
    std::error_code ec;
    const auto parent = std::filesystem::path(path).parent_path();
    if (!parent.empty()) {
        std::filesystem::create_directories(parent, ec);
    }
    std::ofstream ofs(path, std::ios::out | std::ios::trunc);
    if (!ofs.is_open()) {
        if (error_out) *error_out = "Failed to open FX preset file for writing: " + path;
        return false;
    }
    ofs << toFxPresetJsonString(preset);
    if (!ofs.good()) {
        if (error_out) *error_out = "Failed writing FX preset file: " + path;
        return false;
    }
    return true;
}

bool ProjectSerializer::loadFxPresetFromFile(const std::string& path,
                                             FxPresetData& out_preset,
                                             std::string* error_out,
                                             std::vector<std::string>* skipped_types_out) {
    static constexpr uintmax_t kMaxPresetBytes = 4u * 1024u * 1024u;
    std::error_code ec;
    if (!std::filesystem::is_regular_file(path, ec)) {
        if (error_out) *error_out = "FX preset path is not a regular file: " + path;
        return false;
    }
    const uintmax_t fsize = std::filesystem::file_size(path, ec);
    if (ec || fsize > kMaxPresetBytes) {
        if (error_out) *error_out = "FX preset file exceeds size limit: " + path;
        return false;
    }
    std::ifstream ifs(path);
    if (!ifs.is_open()) {
        if (error_out) *error_out = "Failed to open FX preset file for reading: " + path;
        return false;
    }
    std::ostringstream oss;
    oss << ifs.rdbuf();
    if (ifs.bad()) {
        if (error_out) *error_out = "Failed reading FX preset file: " + path;
        return false;
    }
    return fromFxPresetJsonString(oss.str(), out_preset, error_out, skipped_types_out);
}

std::vector<FxPresetData> ProjectSerializer::buildStarterFxPresets() {
    std::vector<FxPresetData> presets;
    presets.reserve(8);

    // 1. Jazz Rootless Comp
    {
        FxPresetData p;
        p.name = "Jazz Rootless Comp";
        p.category = "Jazz";
        p.description = "ii-V-I-vi with 9th chords, Bill Evans Rootless A voicing, smooth voice leading, syncopated comping, and 8th swing";
        p.tags = {"jazz", "comp", "rootless", "chords"};
        p.recommended_bars = 4;
        ChordProgressionParams cpp;
        cpp.preset = ProgressionPreset::Jazz2516;
        p.processors.add(std::make_unique<ChordProgressionProcessor>(cpp));
        ChordParams cgp;
        cgp.quality = ChordQuality::Diatonic9th;
        cgp.follow_song_scale = true;
        p.processors.add(std::make_unique<ChordGeneratorProcessor>(cgp));
        ChordVariationParams cvp;
        cvp.style = VoicingStyle::RootlessA;
        cvp.voice_leading = VoiceLeadingMode::SmoothAll;
        p.processors.add(std::make_unique<ChordVariationProcessor>(cvp));
        RhythmCompParams rcp;
        rcp.preset = RhythmPreset::JazzSyncComp;
        rcp.voicing_split = RhythmVoicingSplit::BassAltTop;
        p.processors.add(std::make_unique<RhythmCompProcessor>(rcp));
        GrooveHumanizerParams gp;
        gp.swing_grid = GrooveSwingGrid::Eighth8;
        gp.swing_pct = 63;
        gp.pocket_ticks = 6;
        gp.accent_preset = GrooveAccentPreset::JazzRide;
        p.processors.add(std::make_unique<GrooveHumanizerProcessor>(gp));
        presets.push_back(std::move(p));
    }

    // 2. Jazz Walking Bass
    {
        FxPresetData p;
        p.name = "Jazz Walking Bass";
        p.category = "Jazz";
        p.description = "Causal 4-beat walking bassline over ii-V-I-vi with 8th swing feel";
        p.tags = {"jazz", "bass", "walking"};
        p.recommended_bars = 4;
        ChordProgressionParams cpp;
        cpp.preset = ProgressionPreset::Jazz2516;
        p.processors.add(std::make_unique<ChordProgressionProcessor>(cpp));
        BasslineParams bp;
        bp.preset = BassPreset::JazzWalking;
        bp.octave_shift = -1;
        bp.swing_pct = 63;
        p.processors.add(std::make_unique<BasslineProcessor>(bp));
        GrooveHumanizerParams gp;
        gp.swing_grid = GrooveSwingGrid::Eighth8;
        gp.swing_pct = 63;
        gp.pocket_ticks = 2;
        p.processors.add(std::make_unique<GrooveHumanizerProcessor>(gp));
        presets.push_back(std::move(p));
    }

    // 3. City Pop EP Chords
    {
        FxPresetData p;
        p.name = "City Pop EP Chords";
        p.category = "CityPop";
        p.description = "Just the Two of Us 9th chords, Drop-2 voicing, EP comping, 16th pocket, and gentle CC10 auto-pan";
        p.tags = {"city-pop", "ep", "chords"};
        p.recommended_bars = 8;
        ChordProgressionParams cpp;
        cpp.preset = ProgressionPreset::CityPopTwoOfUs;
        p.processors.add(std::make_unique<ChordProgressionProcessor>(cpp));
        ChordParams cgp;
        cgp.quality = ChordQuality::Diatonic9th;
        cgp.follow_song_scale = true;
        p.processors.add(std::make_unique<ChordGeneratorProcessor>(cgp));
        ChordVariationParams cvp;
        cvp.style = VoicingStyle::Drop2;
        cvp.voice_leading = VoiceLeadingMode::SmoothAll;
        p.processors.add(std::make_unique<ChordVariationProcessor>(cvp));
        RhythmCompParams rcp;
        rcp.preset = RhythmPreset::CityPopEP;
        p.processors.add(std::make_unique<RhythmCompProcessor>(rcp));
        GrooveHumanizerParams gp;
        gp.swing_grid = GrooveSwingGrid::Sixteenth16;
        gp.swing_pct = 55;
        gp.pocket_ticks = 4;
        p.processors.add(std::make_unique<GrooveHumanizerProcessor>(gp));
        MidiModulatorParams mp;
        mp.cc_number = 10;
        mp.waveform = ModWaveform::Sine;
        mp.rate_ticks = kPPQ * 4;
        mp.min_val = 34;
        mp.max_val = 94;
        p.processors.add(std::make_unique<MidiModulatorProcessor>(mp));
        presets.push_back(std::move(p));
    }

    // 4. City Pop Octave Bass
    {
        FxPresetData p;
        p.name = "City Pop Octave Bass";
        p.category = "CityPop";
        p.description = "Syncopated octave bassline over Just the Two of Us progression";
        p.tags = {"city-pop", "bass", "octave"};
        p.recommended_bars = 8;
        ChordProgressionParams cpp;
        cpp.preset = ProgressionPreset::CityPopTwoOfUs;
        p.processors.add(std::make_unique<ChordProgressionProcessor>(cpp));
        BasslineParams bp;
        bp.preset = BassPreset::CityPopOctave;
        bp.octave_shift = -1;
        bp.octave_jump_pct = 60;
        p.processors.add(std::make_unique<BasslineProcessor>(bp));
        GrooveHumanizerParams gp;
        gp.swing_grid = GrooveSwingGrid::Sixteenth16;
        gp.swing_pct = 55;
        p.processors.add(std::make_unique<GrooveHumanizerProcessor>(gp));
        presets.push_back(std::move(p));
    }

    // 5. Funk Scratch Guitar
    {
        FxPresetData p;
        p.name = "Funk Scratch Guitar";
        p.category = "Funk";
        p.description = "Dorian vamp Min9 guitar fretboard voicing, crisp 16th alternate strum, backbeat pocket, and note-triggered auto-wah";
        p.tags = {"funk", "guitar", "autowah"};
        p.recommended_bars = 2;
        ChordProgressionParams cpp;
        cpp.preset = ProgressionPreset::FunkDorianVamp;
        cpp.follow_song_scale = false;
        cpp.scale = ScaleType::Dorian;
        p.processors.add(std::make_unique<ChordProgressionProcessor>(cpp));
        ChordParams cgp;
        cgp.quality = ChordQuality::Min9;
        p.processors.add(std::make_unique<ChordGeneratorProcessor>(cgp));
        ChordVariationParams cvp;
        cvp.style = VoicingStyle::GuitarFretboard;
        p.processors.add(std::make_unique<ChordVariationProcessor>(cvp));
        RhythmCompParams rcp;
        rcp.preset = RhythmPreset::FunkGuitar16th;
        rcp.gate_pct = 30;
        rcp.strum_mode = RhythmStrumMode::Alternate;
        rcp.strum_ticks = 10;
        p.processors.add(std::make_unique<RhythmCompProcessor>(rcp));
        GrooveHumanizerParams gp;
        gp.swing_grid = GrooveSwingGrid::Sixteenth16;
        gp.swing_pct = 58;
        gp.pocket_ticks = 8;
        gp.accent_preset = GrooveAccentPreset::Backbeat24;
        gp.accent_depth = 65;
        p.processors.add(std::make_unique<GrooveHumanizerProcessor>(gp));
        MidiModulatorParams mp;
        mp.cc_number = 74;
        mp.waveform = ModWaveform::SawDown;
        mp.trigger_mode = ModTriggerMode::WhileNotesHeld;
        mp.rate_ticks = kPPQ / 2;
        mp.min_val = 28;
        mp.max_val = 120;
        p.processors.add(std::make_unique<MidiModulatorProcessor>(mp));
        presets.push_back(std::move(p));
    }

    // 6. Funk 16th Ghost Bass
    {
        FxPresetData p;
        p.name = "Funk 16th Ghost Bass";
        p.category = "Funk";
        p.description = "Dorian vamp syncopated 16th bassline with ghost dead notes and pocket";
        p.tags = {"funk", "bass", "ghost"};
        p.recommended_bars = 2;
        ChordProgressionParams cpp;
        cpp.preset = ProgressionPreset::FunkDorianVamp;
        cpp.follow_song_scale = false;
        cpp.scale = ScaleType::Dorian;
        p.processors.add(std::make_unique<ChordProgressionProcessor>(cpp));
        BasslineParams bp;
        bp.preset = BassPreset::Funk16thGhost;
        bp.octave_shift = -1;
        bp.ghost_pct = 45;
        p.processors.add(std::make_unique<BasslineProcessor>(bp));
        GrooveHumanizerParams gp;
        gp.swing_grid = GrooveSwingGrid::Sixteenth16;
        gp.swing_pct = 58;
        gp.pocket_ticks = 3;
        p.processors.add(std::make_unique<GrooveHumanizerProcessor>(gp));
        presets.push_back(std::move(p));
    }

    // 7. Electronica Trance Gate
    {
        FxPresetData p;
        p.name = "Electronica Trance Gate";
        p.category = "Electronica";
        p.description = "Hypnotic minor chords gated into 16th trance rhythm with quarter-note CC11 sidechain pump";
        p.tags = {"electronica", "trance", "gate", "sidechain"};
        p.recommended_bars = 4;
        ChordProgressionParams cpp;
        cpp.preset = ProgressionPreset::ElectronicaHypnotic;
        cpp.follow_song_scale = false;
        cpp.scale = ScaleType::NaturalMinor;
        p.processors.add(std::make_unique<ChordProgressionProcessor>(cpp));
        ChordParams cgp;
        cgp.quality = ChordQuality::Diatonic7th;
        cgp.follow_song_scale = false;
        cgp.scale = ScaleType::NaturalMinor;
        p.processors.add(std::make_unique<ChordGeneratorProcessor>(cgp));
        RhythmCompParams rcp;
        rcp.preset = RhythmPreset::ElectronicaTranceGate;
        p.processors.add(std::make_unique<RhythmCompProcessor>(rcp));
        MidiModulatorParams mp;
        mp.cc_number = 11;
        mp.waveform = ModWaveform::SidechainPump;
        mp.rate_ticks = kPPQ;
        mp.min_val = 22;
        mp.max_val = 127;
        p.processors.add(std::make_unique<MidiModulatorProcessor>(mp));
        presets.push_back(std::move(p));
    }

    // 8. Electronica Acid 303 Echo
    {
        FxPresetData p;
        p.name = "Electronica Acid 303 Echo";
        p.category = "Electronica";
        p.description = "TB-303 slide bassline with dotted 8th note echo and 2-bar CC74 filter sweep";
        p.tags = {"electronica", "acid", "303", "echo"};
        p.recommended_bars = 4;
        ChordProgressionParams cpp;
        cpp.preset = ProgressionPreset::ElectronicaHypnotic;
        cpp.follow_song_scale = false;
        cpp.scale = ScaleType::NaturalMinor;
        p.processors.add(std::make_unique<ChordProgressionProcessor>(cpp));
        BasslineParams bp;
        bp.preset = BassPreset::ElectronicaAcid303;
        bp.octave_shift = -1;
        bp.slide_pct = 65;
        p.processors.add(std::make_unique<BasslineProcessor>(bp));
        MidiNoteEchoParams ep;
        ep.delay_ticks = (kPPQ * 3) / 4;
        ep.repeats = 3;
        ep.vel_decay_pct = 64;
        p.processors.add(std::make_unique<MidiNoteEchoProcessor>(ep));
        MidiModulatorParams mp;
        mp.cc_number = 74;
        mp.waveform = ModWaveform::SawUp;
        mp.rate_ticks = kPPQ * 8;
        mp.min_val = 24;
        mp.max_val = 127;
        p.processors.add(std::make_unique<MidiModulatorProcessor>(mp));
        presets.push_back(std::move(p));
    }

    // 9. Pop Smooth Piano Chords (ChordOptimizer: Balanced Pop)
    {
        FxPresetData p;
        p.name = "Pop Smooth Piano Chords";
        p.category = "Pop";
        p.description = "I-V-vi-IV diatonic 7th chords globally voice-led with Balanced Pop ChordOptimizer and subtle humanization";
        p.tags = {"pop", "piano", "chords", "optimizer"};
        p.recommended_bars = 4;
        ChordProgressionParams cpp;
        cpp.preset = ProgressionPreset::PopAxis;
        p.processors.add(std::make_unique<ChordProgressionProcessor>(cpp));
        ChordParams cgp;
        cgp.quality = ChordQuality::Diatonic7th;
        cgp.follow_song_scale = true;
        p.processors.add(std::make_unique<ChordGeneratorProcessor>(cgp));
        p.processors.add(std::make_unique<ChordOptimizerProcessor>(
            ChordOptimizerProcessor::presetParams(ChordOptPreset::BalancedPop)));
        GrooveHumanizerParams gp;
        gp.swing_grid = GrooveSwingGrid::Sixteenth16;
        gp.swing_pct = 52;
        gp.humanize_ticks = 6;
        gp.humanize_vel = 6;
        p.processors.add(std::make_unique<GrooveHumanizerProcessor>(gp));
        presets.push_back(std::move(p));
    }

    // 10. Ballad Piano Split Chords (ChordOptimizer: Piano Ballad)
    {
        FxPresetData p;
        p.name = "Ballad Piano Split Chords";
        p.category = "Ballad";
        p.description = "Emotional vi-IV-I-V add9 chords split into left-hand root bass and smooth right-hand voicings with arch contour";
        p.tags = {"ballad", "piano", "split", "optimizer"};
        p.recommended_bars = 4;
        ChordProgressionParams cpp;
        cpp.preset = ProgressionPreset::PopSensitive;
        p.processors.add(std::make_unique<ChordProgressionProcessor>(cpp));
        ChordParams cgp;
        cgp.quality = ChordQuality::DiatonicAdd9;
        cgp.follow_song_scale = true;
        p.processors.add(std::make_unique<ChordGeneratorProcessor>(cgp));
        p.processors.add(std::make_unique<ChordOptimizerProcessor>(
            ChordOptimizerProcessor::presetParams(ChordOptPreset::PianoBallad)));
        GrooveHumanizerParams gp;
        gp.swing_grid = GrooveSwingGrid::Eighth8;
        gp.swing_pct = 52;
        gp.humanize_ticks = 8;
        gp.humanize_vel = 8;
        p.processors.add(std::make_unique<GrooveHumanizerProcessor>(gp));
        presets.push_back(std::move(p));
    }

    // 11. Jazz Smooth Slash Comp (ChordOptimizer: Jazz Smooth)
    {
        FxPresetData p;
        p.name = "Jazz Smooth Slash Comp";
        p.category = "Jazz";
        p.description = "ii-V-I-vi 9th chords optimized with Drop-2/3 smooth slash basslines into Charleston comping and swing pocket";
        p.tags = {"jazz", "comp", "slash", "optimizer"};
        p.recommended_bars = 4;
        ChordProgressionParams cpp;
        cpp.preset = ProgressionPreset::Jazz2516;
        p.processors.add(std::make_unique<ChordProgressionProcessor>(cpp));
        ChordParams cgp;
        cgp.quality = ChordQuality::Diatonic9th;
        cgp.follow_song_scale = true;
        p.processors.add(std::make_unique<ChordGeneratorProcessor>(cgp));
        p.processors.add(std::make_unique<ChordOptimizerProcessor>(
            ChordOptimizerProcessor::presetParams(ChordOptPreset::JazzSmooth)));
        RhythmCompParams rcp;
        rcp.preset = RhythmPreset::JazzCharleston;
        p.processors.add(std::make_unique<RhythmCompProcessor>(rcp));
        GrooveHumanizerParams gp;
        gp.swing_grid = GrooveSwingGrid::Eighth8;
        gp.swing_pct = 62;
        gp.pocket_ticks = 3;
        p.processors.add(std::make_unique<GrooveHumanizerProcessor>(gp));
        presets.push_back(std::move(p));
    }

    // 12. Cinematic Open Strings Pad (ChordOptimizer: Open Cinematic)
    {
        FxPresetData p;
        p.name = "Cinematic Open Strings Pad";
        p.category = "Cinematic";
        p.description = "Epic minor progression spread across wide open voicings with arch soprano contour and 4-bar CC11 swell";
        p.tags = {"cinematic", "strings", "pad", "optimizer"};
        p.recommended_bars = 4;
        ChordProgressionParams cpp;
        cpp.preset = ProgressionPreset::EpicMinor;
        cpp.follow_song_scale = false;
        cpp.scale = ScaleType::NaturalMinor;
        p.processors.add(std::make_unique<ChordProgressionProcessor>(cpp));
        ChordParams cgp;
        cgp.quality = ChordQuality::Diatonic7th;
        cgp.follow_song_scale = false;
        cgp.scale = ScaleType::NaturalMinor;
        p.processors.add(std::make_unique<ChordGeneratorProcessor>(cgp));
        p.processors.add(std::make_unique<ChordOptimizerProcessor>(
            ChordOptimizerProcessor::presetParams(ChordOptPreset::OpenCinematic)));
        MidiModulatorParams mp;
        mp.cc_number = 11;
        mp.waveform = ModWaveform::Sine;
        mp.rate_ticks = kPPQ * 16;
        mp.min_val = 48;
        mp.max_val = 122;
        p.processors.add(std::make_unique<MidiModulatorProcessor>(mp));
        presets.push_back(std::move(p));
    }

    return presets;
}

}  // namespace midiseq
