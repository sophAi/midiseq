#include "midiseq/AlsaMidiBackend.hpp"

#include <alsa/asoundlib.h>

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <thread>

namespace midiseq {

namespace {

std::string toLowerAscii(std::string s) {
    for (char& ch : s) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return s;
}

bool containsCaseInsensitive(const std::string& haystack, const std::string& needle) {
    if (needle.empty()) {
        return true;
    }
    return toLowerAscii(haystack).find(toLowerAscii(needle)) != std::string::npos;
}

}  // namespace

AlsaMidiBackend::~AlsaMidiBackend() {
    close();
}

bool AlsaMidiBackend::open(const std::string& client_name, std::string* error_out) {
    close();
    std::lock_guard<PiMutex> lock(seq_mutex_);

    int err = snd_seq_open(&seq_, "default", SND_SEQ_OPEN_DUPLEX, SND_SEQ_NONBLOCK);
    if (err < 0) {
        if (error_out) {
            *error_out = std::string("snd_seq_open failed: ") + snd_strerror(err);
        }
        seq_ = nullptr;
        return false;
    }

    err = snd_seq_set_client_name(seq_, client_name.c_str());
    if (err < 0) {
        if (error_out) {
            *error_out = std::string("snd_seq_set_client_name failed: ") + snd_strerror(err);
        }
        snd_seq_close(seq_);
        seq_ = nullptr;
        return false;
    }

    client_id_ = snd_seq_client_id(seq_);

    // Enlarge ALSA user-space output buffer AND kernel client output pool for large SysEx batches.
    snd_seq_set_output_buffer_size(seq_, 65536);
    snd_seq_client_pool_t* pool = nullptr;
    snd_seq_client_pool_alloca(&pool);
    if (snd_seq_get_client_pool(seq_, pool) == 0) {
        if (snd_seq_client_pool_get_output_pool(pool) < 1024) {
            snd_seq_client_pool_set_output_pool(pool, 1024);
            snd_seq_set_client_pool(seq_, pool);
        }
    }

    out_port_ = snd_seq_create_simple_port(
        seq_, "MIDI Out (16ch)",
        SND_SEQ_PORT_CAP_READ | SND_SEQ_PORT_CAP_SUBS_READ,
        SND_SEQ_PORT_TYPE_MIDI_GENERIC | SND_SEQ_PORT_TYPE_APPLICATION);
    if (out_port_ < 0) {
        if (error_out) {
            *error_out = std::string("Failed to create MIDI Out port: ") + snd_strerror(out_port_);
        }
        snd_seq_close(seq_);
        seq_ = nullptr;
        client_id_ = -1;
        return false;
    }

    in_port_ = snd_seq_create_simple_port(
        seq_, "MIDI In",
        SND_SEQ_PORT_CAP_WRITE | SND_SEQ_PORT_CAP_SUBS_WRITE,
        SND_SEQ_PORT_TYPE_MIDI_GENERIC | SND_SEQ_PORT_TYPE_APPLICATION);
    if (in_port_ < 0) {
        if (error_out) {
            *error_out = std::string("Failed to create MIDI In port: ") + snd_strerror(in_port_);
        }
        snd_seq_delete_simple_port(seq_, out_port_);
        out_port_ = -1;
        snd_seq_close(seq_);
        seq_ = nullptr;
        client_id_ = -1;
        return false;
    }

    return true;
}

void AlsaMidiBackend::close() noexcept {
    std::lock_guard<PiMutex> lock(seq_mutex_);
    if (seq_) {
        if (out_port_ >= 0) {
            snd_seq_delete_simple_port(seq_, out_port_);
            out_port_ = -1;
        }
        if (in_port_ >= 0) {
            snd_seq_delete_simple_port(seq_, in_port_);
            in_port_ = -1;
        }
        snd_seq_close(seq_);
        seq_ = nullptr;
    }
    client_id_ = -1;
    connected_outputs_.clear();
    connected_inputs_.clear();
}

std::vector<AlsaPortInfo> AlsaMidiBackend::listOutputDestinations() const {
    return enumeratePorts(SND_SEQ_PORT_CAP_WRITE | SND_SEQ_PORT_CAP_SUBS_WRITE);
}

std::vector<AlsaPortInfo> AlsaMidiBackend::listInputSources() const {
    return enumeratePorts(SND_SEQ_PORT_CAP_READ | SND_SEQ_PORT_CAP_SUBS_READ);
}

void AlsaMidiBackend::refreshConnectionsFromAlsa() {
    std::lock_guard<PiMutex> lock(seq_mutex_);
    connected_outputs_.clear();
    connected_inputs_.clear();
    if (!seq_ || client_id_ < 0) {
        return;
    }

    snd_seq_query_subscribe_t* subs = nullptr;
    snd_seq_query_subscribe_alloca(&subs);

    if (out_port_ >= 0) {
        snd_seq_addr_t root{};
        root.client = static_cast<unsigned char>(client_id_);
        root.port = static_cast<unsigned char>(out_port_);
        snd_seq_query_subscribe_set_root(subs, &root);
        snd_seq_query_subscribe_set_type(subs, SND_SEQ_QUERY_SUBS_READ);
        snd_seq_query_subscribe_set_index(subs, 0);
        while (snd_seq_query_port_subscribers(seq_, subs) == 0) {
            const snd_seq_addr_t* addr = snd_seq_query_subscribe_get_addr(subs);
            if (addr) {
                connected_outputs_.emplace_back(static_cast<int>(addr->client),
                                                static_cast<int>(addr->port));
            }
            snd_seq_query_subscribe_set_index(subs, snd_seq_query_subscribe_get_index(subs) + 1);
        }
    }

    if (in_port_ >= 0) {
        snd_seq_addr_t root{};
        root.client = static_cast<unsigned char>(client_id_);
        root.port = static_cast<unsigned char>(in_port_);
        snd_seq_query_subscribe_set_root(subs, &root);
        snd_seq_query_subscribe_set_type(subs, SND_SEQ_QUERY_SUBS_WRITE);
        snd_seq_query_subscribe_set_index(subs, 0);
        while (snd_seq_query_port_subscribers(seq_, subs) == 0) {
            const snd_seq_addr_t* addr = snd_seq_query_subscribe_get_addr(subs);
            if (addr) {
                connected_inputs_.emplace_back(static_cast<int>(addr->client),
                                               static_cast<int>(addr->port));
            }
            snd_seq_query_subscribe_set_index(subs, snd_seq_query_subscribe_get_index(subs) + 1);
        }
    }
}

bool AlsaMidiBackend::findOutputDestination(const std::string& client_substr,
                                            const std::string& port_substr,
                                            AlsaPortInfo& out_info) const {
    const auto outs = listOutputDestinations();
    for (const auto& p : outs) {
        if (containsCaseInsensitive(p.client_name, client_substr) &&
            containsCaseInsensitive(p.port_name, port_substr)) {
            out_info = p;
            return true;
        }
    }
    return false;
}

bool AlsaMidiBackend::findPortByName(const std::vector<AlsaPortInfo>& ports,
                                     const std::string& client_name,
                                     const std::string& port_name,
                                     AlsaPortInfo& out_info) {
    if (client_name.empty() && port_name.empty()) {
        return false;
    }
    for (const auto& p : ports) {
        if (p.client_name == client_name && p.port_name == port_name) {
            out_info = p;
            return true;
        }
    }
    const std::string lc_client = toLowerAscii(client_name);
    const std::string lc_port = toLowerAscii(port_name);
    for (const auto& p : ports) {
        if (toLowerAscii(p.client_name) == lc_client &&
            toLowerAscii(p.port_name) == lc_port) {
            out_info = p;
            return true;
        }
    }
    return false;
}

bool AlsaMidiBackend::connectDefaultOutput(const std::string& client_substr,
                                           const std::string& port_substr,
                                           AlsaPortInfo* matched_out,
                                           std::string* error_out) {
    AlsaPortInfo info;
    if (!findOutputDestination(client_substr, port_substr, info)) {
        if (error_out) {
            *error_out = "Default MIDI output not found: " + client_substr + " / " + port_substr;
        }
        return false;
    }
    if (!connectOutputTo(info.client_id, info.port_id, error_out)) {
        return false;
    }
    if (matched_out) {
        *matched_out = info;
    }
    return true;
}

std::vector<AlsaPortInfo> AlsaMidiBackend::enumeratePorts(unsigned int required_caps) const {
    std::lock_guard<PiMutex> lock(seq_mutex_);
    std::vector<AlsaPortInfo> result;
    if (!seq_) {
        return result;
    }

    snd_seq_client_info_t* cinfo = nullptr;
    snd_seq_port_info_t* pinfo = nullptr;
    snd_seq_client_info_alloca(&cinfo);
    snd_seq_port_info_alloca(&pinfo);

    snd_seq_client_info_set_client(cinfo, -1);
    while (snd_seq_query_next_client(seq_, cinfo) >= 0) {
        const int cid = snd_seq_client_info_get_client(cinfo);
        if (cid == client_id_) {
            continue;  // Exclude self
        }
        const char* cname = snd_seq_client_info_get_name(cinfo);

        snd_seq_port_info_set_client(pinfo, cid);
        snd_seq_port_info_set_port(pinfo, -1);
        while (snd_seq_query_next_port(seq_, pinfo) >= 0) {
            const unsigned int caps = snd_seq_port_info_get_capability(pinfo);
            if ((caps & required_caps) == required_caps) {
                AlsaPortInfo info;
                info.client_id = cid;
                info.port_id = snd_seq_port_info_get_port(pinfo);
                info.client_name = cname ? cname : "";
                const char* pname = snd_seq_port_info_get_name(pinfo);
                info.port_name = pname ? pname : "";
                info.caps = caps;
                result.push_back(std::move(info));
            }
        }
    }

    return result;
}

bool AlsaMidiBackend::connectOutputTo(int client_id, int port_id, std::string* error_out) {
    std::lock_guard<PiMutex> lock(seq_mutex_);
    if (!seq_ || out_port_ < 0) {
        if (error_out) {
            *error_out = "ALSA sequencer output port is not open";
        }
        return false;
    }
    const int err = snd_seq_connect_to(seq_, out_port_, client_id, port_id);
    if (err < 0) {
        if (error_out) {
            *error_out = std::string("snd_seq_connect_to(") + std::to_string(client_id) + ":" +
                         std::to_string(port_id) + ") failed: " + snd_strerror(err);
        }
        return false;
    }
    if (std::find(connected_outputs_.begin(), connected_outputs_.end(),
                  std::make_pair(client_id, port_id)) == connected_outputs_.end()) {
        connected_outputs_.emplace_back(client_id, port_id);
    }
    return true;
}

bool AlsaMidiBackend::connectOutputExclusive(int client_id, int port_id, std::string* error_out) {
    refreshConnectionsFromAlsa();
    const auto existing = connectedOutputs();
    bool already_connected = false;
    for (const auto& [c, p] : existing) {
        if (c == client_id && p == port_id) {
            already_connected = true;
            continue;
        }
        (void)disconnectOutputFrom(c, p, nullptr);
    }
    if (!already_connected) {
        return connectOutputTo(client_id, port_id, error_out);
    }
    return true;
}

bool AlsaMidiBackend::connectDefaultOutputExclusive(const std::string& client_substr,
                                                    const std::string& port_substr,
                                                    AlsaPortInfo* matched_out,
                                                    std::string* error_out) {
    AlsaPortInfo info;
    if (!findOutputDestination(client_substr, port_substr, info)) {
        if (error_out) {
            *error_out = "Default MIDI output not found: " + client_substr + " / " + port_substr;
        }
        return false;
    }
    if (!connectOutputExclusive(info.client_id, info.port_id, error_out)) {
        return false;
    }
    if (matched_out) {
        *matched_out = info;
    }
    return true;
}

bool AlsaMidiBackend::isConnectedToOutput(const std::string& client_substr,
                                          const std::string& port_substr) {
    refreshConnectionsFromAlsa();
    const auto outs = listOutputDestinations();
    const auto conns = connectedOutputs();
    for (const auto& [cid, pid] : conns) {
        for (const auto& p : outs) {
            if (p.client_id == cid && p.port_id == pid &&
                containsCaseInsensitive(p.client_name, client_substr) &&
                containsCaseInsensitive(p.port_name, port_substr)) {
                return true;
            }
        }
    }
    return false;
}

bool AlsaMidiBackend::connectInputFrom(int client_id, int port_id, std::string* error_out) {
    std::lock_guard<PiMutex> lock(seq_mutex_);
    if (!seq_ || in_port_ < 0) {
        if (error_out) {
            *error_out = "ALSA sequencer input port is not open";
        }
        return false;
    }
    const int err = snd_seq_connect_from(seq_, in_port_, client_id, port_id);
    if (err < 0) {
        if (error_out) {
            *error_out = std::string("snd_seq_connect_from(") + std::to_string(client_id) + ":" +
                         std::to_string(port_id) + ") failed: " + snd_strerror(err);
        }
        return false;
    }
    if (std::find(connected_inputs_.begin(), connected_inputs_.end(),
                  std::make_pair(client_id, port_id)) == connected_inputs_.end()) {
        connected_inputs_.emplace_back(client_id, port_id);
    }
    return true;
}

bool AlsaMidiBackend::disconnectOutputFrom(int client_id, int port_id, std::string* error_out) {
    std::lock_guard<PiMutex> lock(seq_mutex_);
    if (!seq_ || out_port_ < 0) {
        if (error_out) {
            *error_out = "ALSA sequencer output port is not open";
        }
        return false;
    }
    const int err = snd_seq_disconnect_to(seq_, out_port_, client_id, port_id);
    if (err < 0) {
        if (error_out) {
            *error_out = std::string("snd_seq_disconnect_to(") + std::to_string(client_id) + ":" +
                         std::to_string(port_id) + ") failed: " + snd_strerror(err);
        }
        return false;
    }
    connected_outputs_.erase(
        std::remove(connected_outputs_.begin(), connected_outputs_.end(), std::make_pair(client_id, port_id)),
        connected_outputs_.end());
    return true;
}

bool AlsaMidiBackend::disconnectInputFrom(int client_id, int port_id, std::string* error_out) {
    std::lock_guard<PiMutex> lock(seq_mutex_);
    if (!seq_ || in_port_ < 0) {
        if (error_out) {
            *error_out = "ALSA sequencer input port is not open";
        }
        return false;
    }
    const int err = snd_seq_disconnect_from(seq_, in_port_, client_id, port_id);
    if (err < 0) {
        if (error_out) {
            *error_out = std::string("snd_seq_disconnect_from(") + std::to_string(client_id) + ":" +
                         std::to_string(port_id) + ") failed: " + snd_strerror(err);
        }
        return false;
    }
    connected_inputs_.erase(
        std::remove(connected_inputs_.begin(), connected_inputs_.end(), std::make_pair(client_id, port_id)),
        connected_inputs_.end());
    return true;
}

bool AlsaMidiBackend::isOutputConnected(int client_id, int port_id) const {
    std::lock_guard<PiMutex> lock(seq_mutex_);
    return std::find(connected_outputs_.begin(), connected_outputs_.end(),
                     std::make_pair(client_id, port_id)) != connected_outputs_.end();
}

bool AlsaMidiBackend::isInputConnected(int client_id, int port_id) const {
    std::lock_guard<PiMutex> lock(seq_mutex_);
    return std::find(connected_inputs_.begin(), connected_inputs_.end(),
                     std::make_pair(client_id, port_id)) != connected_inputs_.end();
}

std::vector<std::pair<int, int>> AlsaMidiBackend::connectedOutputs() const {
    std::lock_guard<PiMutex> lock(seq_mutex_);
    return connected_outputs_;
}

std::vector<std::pair<int, int>> AlsaMidiBackend::connectedInputs() const {
    std::lock_guard<PiMutex> lock(seq_mutex_);
    return connected_inputs_;
}

bool AlsaMidiBackend::parsePortAddress(const std::string& addr, int& client_id, int& port_id) {
    const auto colon = addr.find(':');
    if (colon == std::string::npos || colon == 0 || colon + 1 >= addr.size()) {
        return false;
    }
    const std::string c_str = addr.substr(0, colon);
    const std::string p_str = addr.substr(colon + 1);

    char* c_end = nullptr;
    char* p_end = nullptr;
    const long c = std::strtol(c_str.c_str(), &c_end, 10);
    const long p = std::strtol(p_str.c_str(), &p_end, 10);
    if (c_end != c_str.c_str() + c_str.size() || p_end != p_str.c_str() + p_str.size()) {
        return false;
    }
    if (c < 0 || c > 255 || p < 0 || p > 255) {
        return false;
    }
    client_id = static_cast<int>(c);
    port_id = static_cast<int>(p);
    return true;
}

bool AlsaMidiBackend::sendDirect(const MidiMessage& msg, bool drain) {
    std::lock_guard<PiMutex> lock(seq_mutex_);
    if (!seq_ || out_port_ < 0) {
        return false;
    }

    snd_seq_event_t ev;
    snd_seq_ev_clear(&ev);
    snd_seq_ev_set_source(&ev, out_port_);
    snd_seq_ev_set_subs(&ev);
    snd_seq_ev_set_direct(&ev);

    switch (msg.type) {
        case MidiEventType::NoteOn:
            snd_seq_ev_set_noteon(&ev, msg.channel & 0x0F, msg.data1 & 0x7F, msg.data2 & 0x7F);
            break;
        case MidiEventType::NoteOff:
            snd_seq_ev_set_noteoff(&ev, msg.channel & 0x0F, msg.data1 & 0x7F, msg.data2 & 0x7F);
            break;
        case MidiEventType::ControlChange:
            snd_seq_ev_set_controller(&ev, msg.channel & 0x0F, msg.data1 & 0x7F, msg.data2 & 0x7F);
            break;
        case MidiEventType::ProgramChange:
            snd_seq_ev_set_pgmchange(&ev, msg.channel & 0x0F, msg.data1 & 0x7F);
            break;
        case MidiEventType::PitchBend:
            snd_seq_ev_set_pitchbend(&ev, msg.channel & 0x0F, msg.pitch_bend);
            break;
        case MidiEventType::ChannelPressure:
            snd_seq_ev_set_chanpress(&ev, msg.channel & 0x0F, msg.data1 & 0x7F);
            break;
        case MidiEventType::Clock:
            ev.type = SND_SEQ_EVENT_CLOCK;
            break;
        case MidiEventType::Start:
            ev.type = SND_SEQ_EVENT_START;
            break;
        case MidiEventType::Continue:
            ev.type = SND_SEQ_EVENT_CONTINUE;
            break;
        case MidiEventType::Stop:
            ev.type = SND_SEQ_EVENT_STOP;
            break;
    }

    const int err = snd_seq_event_output(seq_, &ev);
    if (err < 0) {
        return false;
    }
    if (drain) {
        snd_seq_drain_output(seq_);
    }
    return true;
}

bool AlsaMidiBackend::sendSysEx(const std::vector<uint8_t>& bytes, bool drain) {
    if (bytes.size() < 2 || bytes.front() != 0xF0 || bytes.back() != 0xF7) {
        return false;
    }

    constexpr int kMaxRetries = 25;
    int err = -EAGAIN;
    for (int attempt = 0; attempt < kMaxRetries; ++attempt) {
        {
            std::lock_guard<PiMutex> lock(seq_mutex_);
            if (!seq_ || out_port_ < 0) {
                return false;
            }
            snd_seq_event_t ev;
            snd_seq_ev_clear(&ev);
            snd_seq_ev_set_source(&ev, out_port_);
            snd_seq_ev_set_subs(&ev);
            snd_seq_ev_set_direct(&ev);
            snd_seq_ev_set_sysex(&ev, static_cast<unsigned int>(bytes.size()),
                                 const_cast<uint8_t*>(bytes.data()));
            err = snd_seq_event_output(seq_, &ev);
            if (err >= 0) {
                if (!drain) {
                    return true;
                }
                if (snd_seq_drain_output(seq_) == 0) {
                    return true;
                }
                break;
            }
            if (err == -EAGAIN || err == -ENOMEM) {
                snd_seq_drain_output(seq_);
            } else {
                return false;
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    if (err < 0) {
        return false;
    }
    if (drain) {
        for (int attempt = 0; attempt < 25; ++attempt) {
            int rc = 0;
            {
                std::lock_guard<PiMutex> lock(seq_mutex_);
                if (!seq_) return false;
                rc = snd_seq_drain_output(seq_);
            }
            if (rc == 0 || (rc < 0 && rc != -EAGAIN)) {
                return rc == 0;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }
    return true;
}

SysExSendResult AlsaMidiBackend::trySendSysEx(const std::vector<uint8_t>& bytes, bool drain) {
    if (bytes.size() < 2 || bytes.front() != 0xF0 || bytes.back() != 0xF7) {
        return SysExSendResult::Error;
    }
    std::lock_guard<PiMutex> lock(seq_mutex_);
    if (!seq_ || out_port_ < 0) {
        return SysExSendResult::Error;
    }
    snd_seq_event_t ev;
    snd_seq_ev_clear(&ev);
    snd_seq_ev_set_source(&ev, out_port_);
    snd_seq_ev_set_subs(&ev);
    snd_seq_ev_set_direct(&ev);
    snd_seq_ev_set_sysex(&ev, static_cast<unsigned int>(bytes.size()),
                         const_cast<uint8_t*>(bytes.data()));
    const int err = snd_seq_event_output(seq_, &ev);
    if (err < 0) {
        if (err == -EAGAIN || err == -ENOMEM) {
            snd_seq_drain_output(seq_);
            return SysExSendResult::WouldBlock;
        }
        return SysExSendResult::Error;
    }
    if (!drain) {
        return SysExSendResult::Sent;
    }
    const int rc = snd_seq_drain_output(seq_);
    if (rc == 0) {
        return SysExSendResult::Sent;
    }
    if (rc > 0 || rc == -EAGAIN) {
        return SysExSendResult::DrainPending;
    }
    return SysExSendResult::Error;
}

bool AlsaMidiBackend::sendSysExBatch(const std::vector<std::vector<uint8_t>>& packets,
                                     int pacing_ms,
                                     std::function<void(size_t sent, size_t total)> progress_cb,
                                     std::string* error_out) {
    if (!isOpen()) {
        if (error_out) *error_out = "ALSA sequencer output port is not open";
        return false;
    }
    const int base_delay = std::clamp(pacing_ms, 0, 50);
    const size_t total = packets.size();
    for (size_t i = 0; i < total; ++i) {
        const auto& pkt = packets[i];
        if (!sendSysEx(pkt, true)) {
            if (error_out) {
                *error_out = "Failed sending SysEx packet " + std::to_string(i + 1) +
                             " / " + std::to_string(total);
            }
            return false;
        }
        if (progress_cb) {
            progress_cb(i + 1, total);
        }
        if (i + 1 < total) {
            const int delay_ms = base_delay + (pkt.size() > 1024 ? 2 : 0);
            if (delay_ms > 0) {
                std::this_thread::sleep_for(std::chrono::milliseconds(delay_ms));
            }
        }
    }
    return true;
}

void AlsaMidiBackend::drainOutput() {
    std::lock_guard<PiMutex> lock(seq_mutex_);
    if (seq_) {
        snd_seq_drain_output(seq_);
    }
}

int AlsaMidiBackend::drainOutputStatus() {
    std::lock_guard<PiMutex> lock(seq_mutex_);
    if (!seq_) {
        return 0;
    }
    return snd_seq_drain_output(seq_);
}

bool AlsaMidiBackend::pollInput(MidiMessage& out_msg) {
    std::lock_guard<PiMutex> lock(seq_mutex_);
    if (!seq_) {
        return false;
    }

    while (true) {
        snd_seq_event_t* ev = nullptr;
        const int err = snd_seq_event_input(seq_, &ev);
        if (err == -EAGAIN || err < 0 || !ev) {
            return false;
        }

        switch (ev->type) {
            case SND_SEQ_EVENT_NOTEON: {
                const uint8_t ch = static_cast<uint8_t>(ev->data.note.channel & 0x0F);
                const uint8_t pitch = static_cast<uint8_t>(ev->data.note.note & 0x7F);
                const uint8_t vel = static_cast<uint8_t>(ev->data.note.velocity & 0x7F);
                if (vel == 0) {
                    out_msg = MidiMessage::noteOff(ch, pitch, 0);
                } else {
                    out_msg = MidiMessage::noteOn(ch, pitch, vel);
                }
                return true;
            }
            case SND_SEQ_EVENT_NOTEOFF:
                out_msg = MidiMessage::noteOff(
                    static_cast<uint8_t>(ev->data.note.channel & 0x0F),
                    static_cast<uint8_t>(ev->data.note.note & 0x7F),
                    static_cast<uint8_t>(ev->data.note.velocity & 0x7F));
                return true;
            case SND_SEQ_EVENT_CONTROLLER:
                out_msg = MidiMessage::cc(
                    static_cast<uint8_t>(ev->data.control.channel & 0x0F),
                    static_cast<uint8_t>(ev->data.control.param & 0x7F),
                    static_cast<uint8_t>(ev->data.control.value & 0x7F));
                return true;
            case SND_SEQ_EVENT_PGMCHANGE:
                out_msg = MidiMessage::programChange(
                    static_cast<uint8_t>(ev->data.control.channel & 0x0F),
                    static_cast<uint8_t>(ev->data.control.value & 0x7F));
                return true;
            case SND_SEQ_EVENT_PITCHBEND:
                out_msg = MidiMessage::pitchBend(
                    static_cast<uint8_t>(ev->data.control.channel & 0x0F),
                    static_cast<int16_t>(std::clamp(ev->data.control.value, -8192, 8191)));
                return true;
            case SND_SEQ_EVENT_CHANPRESS:
                out_msg = MidiMessage::channelPressure(
                    static_cast<uint8_t>(ev->data.control.channel & 0x0F),
                    static_cast<uint8_t>(ev->data.control.value & 0x7F));
                return true;
            default:
                // Ignore unsupported system/meta events and keep polling.
                break;
        }
    }
}

}  // namespace midiseq
