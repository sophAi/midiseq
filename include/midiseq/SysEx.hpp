#pragma once

#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace midiseq {

enum class SysExResetType : uint8_t {
    GM = 0,
    GS,
    XG
};

inline std::vector<uint8_t> buildSysExReset(SysExResetType type) {
    switch (type) {
        case SysExResetType::GM:
            // Universal Non-RT GM System On
            return {0xF0, 0x7E, 0x7F, 0x09, 0x01, 0xF7};
        case SysExResetType::GS:
            // Roland GS Reset
            return {0xF0, 0x41, 0x10, 0x42, 0x12, 0x40, 0x00, 0x7F, 0x00, 0x41, 0xF7};
        case SysExResetType::XG:
            // Yamaha XG System On
            return {0xF0, 0x43, 0x10, 0x4C, 0x00, 0x00, 0x7E, 0x00, 0xF7};
    }
    return {0xF0, 0x7E, 0x7F, 0x09, 0x01, 0xF7};
}

inline const char* sysExResetName(SysExResetType type) noexcept {
    switch (type) {
        case SysExResetType::GM: return "GM System On";
        case SysExResetType::GS: return "Roland GS Reset";
        case SysExResetType::XG: return "Yamaha XG System On";
    }
    return "GM System On";
}

// Parses whitespace- or comma-separated hex bytes (e.g. "F0 7E 7F 09 01 F7").
inline bool parseSysExHex(const std::string& hex,
                          std::vector<uint8_t>& out,
                          std::string* error_out = nullptr) {
    out.clear();
    size_t i = 0;
    while (i < hex.size()) {
        while (i < hex.size() && (std::isspace(static_cast<unsigned char>(hex[i])) || hex[i] == ',')) {
            ++i;
        }
        if (i >= hex.size()) {
            break;
        }
        size_t start = i;
        while (i < hex.size() && !std::isspace(static_cast<unsigned char>(hex[i])) && hex[i] != ',') {
            ++i;
        }
        std::string tok = hex.substr(start, i - start);
        if (tok.size() >= 2 && tok[0] == '0' && (tok[1] == 'x' || tok[1] == 'X')) {
            tok = tok.substr(2);
        }
        if (tok.empty() || tok.size() > 2 ||
            !std::isxdigit(static_cast<unsigned char>(tok[0])) ||
            (tok.size() == 2 && !std::isxdigit(static_cast<unsigned char>(tok[1])))) {
            if (error_out) {
                *error_out = "Invalid hex byte token: " + tok;
            }
            out.clear();
            return false;
        }
        char* end = nullptr;
        const unsigned long val = std::strtoul(tok.c_str(), &end, 16);
        if (end != tok.c_str() + tok.size() || val > 0xFF) {
            if (error_out) {
                *error_out = "Invalid hex byte value: " + tok;
            }
            out.clear();
            return false;
        }
        out.push_back(static_cast<uint8_t>(val));
    }

    if (out.size() < 3 || out.front() != 0xF0 || out.back() != 0xF7) {
        if (error_out) {
            *error_out = "SysEx message must start with F0, end with F7, and contain at least 3 bytes";
        }
        out.clear();
        return false;
    }
    for (size_t k = 1; k + 1 < out.size(); ++k) {
        if (out[k] > 0x7F) {
            if (error_out) {
                *error_out = "SysEx payload byte must be 7-bit (00..7F)";
            }
            out.clear();
            return false;
        }
    }
    return true;
}

inline std::string formatSysExHex(const std::vector<uint8_t>& bytes) {
    static constexpr char kHex[] = "0123456789ABCDEF";
    std::string out;
    if (bytes.empty()) {
        return out;
    }
    out.reserve(bytes.size() * 3 - 1);
    for (size_t i = 0; i < bytes.size(); ++i) {
        if (i > 0) {
            out.push_back(' ');
        }
        out.push_back(kHex[(bytes[i] >> 4) & 0x0F]);
        out.push_back(kHex[bytes[i] & 0x0F]);
    }
    return out;
}

// Extracts concatenated 0xF0 ... 0xF7 SysEx packets from a raw binary .syx buffer.
inline bool parseSyxBytes(const std::vector<uint8_t>& raw,
                          std::vector<std::vector<uint8_t>>& out_packets,
                          std::string* error_out = nullptr) {
    out_packets.clear();
    bool in_syx = false;
    std::vector<uint8_t> current;
    for (uint8_t b : raw) {
        if (b == 0xF0) {
            if (in_syx) {
                if (error_out) {
                    *error_out = "Nested/unterminated F0 encountered inside SysEx packet";
                }
                out_packets.clear();
                return false;
            }
            current.clear();
            current.push_back(b);
            in_syx = true;
        } else if (in_syx) {
            if (b == 0xF7) {
                current.push_back(b);
                if (current.size() < 3) {
                    if (error_out) {
                        *error_out = "SysEx packet too short (< 3 bytes)";
                    }
                    out_packets.clear();
                    return false;
                }
                out_packets.push_back(std::move(current));
                current.clear();
                in_syx = false;
            } else if (b >= 0xF8) {
                // Ignore interleaved MIDI realtime bytes per spec.
                continue;
            } else if (b >= 0x80) {
                if (error_out) {
                    *error_out = "Illegal status byte inside SysEx payload";
                }
                out_packets.clear();
                return false;
            } else {
                current.push_back(b);
            }
        }
    }
    if (in_syx) {
        if (error_out) {
            *error_out = "Unterminated SysEx packet at EOF (missing F7)";
        }
        out_packets.clear();
        return false;
    }
    if (out_packets.empty()) {
        if (error_out) {
            *error_out = "No valid F0..F7 SysEx packets found in .syx data";
        }
        return false;
    }
    return true;
}

inline bool loadSyxFile(const std::string& path,
                        std::vector<std::vector<uint8_t>>& out_packets,
                        std::string* error_out = nullptr) {
    static constexpr uintmax_t kMaxSyxFileBytes = 16u * 1024u * 1024u;
    std::error_code ec;
    if (!std::filesystem::is_regular_file(path, ec)) {
        if (error_out) {
            *error_out = ".syx path is not a regular file: " + path;
        }
        return false;
    }
    const uintmax_t fsize = std::filesystem::file_size(path, ec);
    if (ec || fsize == 0 || fsize > kMaxSyxFileBytes) {
        if (error_out) {
            *error_out = ".syx file is empty or exceeds size limit: " + path;
        }
        return false;
    }
    std::ifstream ifs(path, std::ios::in | std::ios::binary);
    if (!ifs.is_open()) {
        if (error_out) {
            *error_out = "Failed to open .syx file: " + path;
        }
        return false;
    }
    std::vector<uint8_t> buf(static_cast<size_t>(fsize));
    if (!ifs.read(reinterpret_cast<char*>(buf.data()), static_cast<std::streamsize>(fsize))) {
        if (error_out) {
            *error_out = "Failed reading .syx file: " + path;
        }
        return false;
    }
    return parseSyxBytes(buf, out_packets, error_out);
}

inline bool saveSyxFile(const std::string& path,
                        const std::vector<std::vector<uint8_t>>& packets,
                        std::string* error_out = nullptr) {
    if (packets.empty()) {
        if (error_out) {
            *error_out = "No SysEx packets to save";
        }
        return false;
    }
    for (const auto& pkt : packets) {
        if (pkt.size() < 3 || pkt.front() != 0xF0 || pkt.back() != 0xF7) {
            if (error_out) {
                *error_out = "Invalid SysEx packet (expected F0..F7, >= 3 bytes)";
            }
            return false;
        }
        for (size_t k = 1; k + 1 < pkt.size(); ++k) {
            if (pkt[k] > 0x7F) {
                if (error_out) {
                    *error_out = "Invalid SysEx payload byte (> 7F)";
                }
                return false;
            }
        }
    }
    std::ofstream ofs(path, std::ios::out | std::ios::binary | std::ios::trunc);
    if (!ofs.is_open()) {
        if (error_out) {
            *error_out = "Failed to open .syx file for writing: " + path;
        }
        return false;
    }
    for (const auto& pkt : packets) {
        ofs.write(reinterpret_cast<const char*>(pkt.data()), static_cast<std::streamsize>(pkt.size()));
    }
    if (!ofs.good()) {
        if (error_out) {
            *error_out = "Failed writing .syx file: " + path;
        }
        return false;
    }
    return true;
}

}  // namespace midiseq
