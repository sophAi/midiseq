#pragma once

#include <cctype>
#include <cstdint>
#include <cstdlib>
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
        if (tok.empty() || tok.size() > 2) {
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

    if (out.size() < 2 || out.front() != 0xF0 || out.back() != 0xF7) {
        if (error_out) {
            *error_out = "SysEx message must start with F0 and end with F7";
        }
        out.clear();
        return false;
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
            current.clear();
            current.push_back(b);
            in_syx = true;
        } else if (in_syx) {
            current.push_back(b);
            if (b == 0xF7) {
                if (current.size() >= 2) {
                    out_packets.push_back(std::move(current));
                }
                current.clear();
                in_syx = false;
            }
        }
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
    std::ifstream ifs(path, std::ios::in | std::ios::binary | std::ios::ate);
    if (!ifs.is_open()) {
        if (error_out) {
            *error_out = "Failed to open .syx file: " + path;
        }
        return false;
    }
    const std::streamsize sz = ifs.tellg();
    if (sz <= 0) {
        if (error_out) {
            *error_out = ".syx file is empty: " + path;
        }
        return false;
    }
    ifs.seekg(0, std::ios::beg);
    std::vector<uint8_t> buf(static_cast<size_t>(sz));
    if (!ifs.read(reinterpret_cast<char*>(buf.data()), sz)) {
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
    std::ofstream ofs(path, std::ios::out | std::ios::binary | std::ios::trunc);
    if (!ofs.is_open()) {
        if (error_out) {
            *error_out = "Failed to open .syx file for writing: " + path;
        }
        return false;
    }
    for (const auto& pkt : packets) {
        if (pkt.size() >= 2 && pkt.front() == 0xF0 && pkt.back() == 0xF7) {
            ofs.write(reinterpret_cast<const char*>(pkt.data()), static_cast<std::streamsize>(pkt.size()));
        }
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
