#pragma once

#include "midiseq/Types.hpp"

#include <functional>
#include <string>
#include <utility>
#include <vector>

struct _snd_seq;
typedef struct _snd_seq snd_seq_t;

namespace midiseq {

inline constexpr const char* kDefaultSyxgClientName = "SYXG100-Hybrid";
inline constexpr const char* kDefaultSyxgPortName = "MIDI In";

class IMidiBackend {
public:
    virtual ~IMidiBackend() = default;
    virtual bool sendDirect(const MidiMessage& msg, bool drain = true) = 0;
    virtual bool sendSysEx(const std::vector<uint8_t>& bytes, bool drain = true) {
        (void)bytes;
        (void)drain;
        return false;
    }
    virtual void drainOutput() = 0;
    virtual bool pollInput(MidiMessage& out_msg) = 0;
};

struct AlsaPortInfo {
    int client_id = -1;
    int port_id = -1;
    std::string client_name;
    std::string port_name;
    unsigned int caps = 0;

    std::string address() const {
        return std::to_string(client_id) + ":" + std::to_string(port_id);
    }
};

class AlsaMidiBackend final : public IMidiBackend {
public:
    AlsaMidiBackend() = default;
    ~AlsaMidiBackend() override;

    AlsaMidiBackend(const AlsaMidiBackend&) = delete;
    AlsaMidiBackend& operator=(const AlsaMidiBackend&) = delete;

    bool open(const std::string& client_name, std::string* error_out = nullptr);
    void close() noexcept;
    bool isOpen() const noexcept { return seq_ != nullptr; }

    int clientId() const noexcept { return client_id_; }
    int outputPortId() const noexcept { return out_port_; }
    int inputPortId() const noexcept { return in_port_; }

    std::vector<AlsaPortInfo> listOutputDestinations() const;
    std::vector<AlsaPortInfo> listInputSources() const;
    void refreshConnectionsFromAlsa();

    bool findOutputDestination(const std::string& client_substr,
                               const std::string& port_substr,
                               AlsaPortInfo& out_info) const;
    bool connectDefaultOutput(const std::string& client_substr,
                              const std::string& port_substr,
                              AlsaPortInfo* matched_out = nullptr,
                              std::string* error_out = nullptr);

    bool connectOutputTo(int client_id, int port_id, std::string* error_out = nullptr);
    bool connectInputFrom(int client_id, int port_id, std::string* error_out = nullptr);
    bool disconnectOutputFrom(int client_id, int port_id, std::string* error_out = nullptr);
    bool disconnectInputFrom(int client_id, int port_id, std::string* error_out = nullptr);

    bool isOutputConnected(int client_id, int port_id) const;
    bool isInputConnected(int client_id, int port_id) const;
    std::vector<std::pair<int, int>> connectedOutputs() const { return connected_outputs_; }
    std::vector<std::pair<int, int>> connectedInputs() const { return connected_inputs_; }

    static bool parsePortAddress(const std::string& addr, int& client_id, int& port_id);

    bool sendDirect(const MidiMessage& msg, bool drain = true) override;
    bool sendSysEx(const std::vector<uint8_t>& bytes, bool drain = true) override;
    // Sends a batch of F0..F7 SysEx packets with inter-packet pacing to prevent
    // ALSA pool exhaustion and downstream stdout/pipe saturation on large batches.
    bool sendSysExBatch(const std::vector<std::vector<uint8_t>>& packets,
                        int pacing_ms = 3,
                        std::function<void(size_t sent, size_t total)> progress_cb = nullptr,
                        std::string* error_out = nullptr);
    void drainOutput() override;
    bool pollInput(MidiMessage& out_msg) override;

private:
    std::vector<AlsaPortInfo> enumeratePorts(unsigned int required_caps) const;

    snd_seq_t* seq_ = nullptr;
    int client_id_ = -1;
    int out_port_ = -1;
    int in_port_ = -1;
    std::vector<std::pair<int, int>> connected_outputs_;
    std::vector<std::pair<int, int>> connected_inputs_;
};

}  // namespace midiseq
