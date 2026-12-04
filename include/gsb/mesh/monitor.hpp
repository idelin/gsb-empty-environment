#pragma once

#include "gsb/mesh/replay.hpp"
#include "gsb/mesh/transport.hpp"
#include "gsb/mesh/network.hpp"

#include <cstddef>
#include <string>
#include <vector>

namespace gsb::mesh {

struct SubnetAppKey {
    std::string name;
    AesKey key{};
};

struct SubnetConfig {
    std::string name;
    AesKey net_key{};
    std::uint32_t iv_index = 0;
    bool accept_previous_iv = false;
    std::vector<SubnetAppKey> app_keys;

    // Empty lists mean no source/destination allowlist beyond protocol
    // address validity.
    std::vector<std::uint16_t> allowed_sources;
    std::vector<std::uint16_t> allowed_destinations;
};

struct DeviceKeyEntry {
    std::string name;
    AesKey key{};
    std::uint16_t source = 0;
};

struct TransportSummary {
    bool segmented = false;
    bool application_key = false;
    bool szmic = false;
    Byte aid = 0;
    std::uint16_t seq_zero = 0;
    Byte segment_offset = 0;
    Byte segment_last = 0;
    std::size_t trans_mic_length = kTransMicShortSize;
};

struct MonitorOptions {
    ReplayConfig replay{};
};

struct PacketVerdict {
    MeshStatus status = MeshStatus::Ok;
    std::string message;
    std::size_t subnet_index = static_cast<std::size_t>(-1);
    std::string subnet_name;
    std::uint64_t seq_auth = 0;
    bool network_control = false;
    bool segment_pending = false;
    std::size_t segments_received = 0;

    NetworkPduInfo network;
    TransportSummary transport;
    VerifiedAccessMessage access;
};

// Stateful offline arbiter for a sequence of raw Bluetooth Mesh Network PDUs.
// It selects NID/subnet material, verifies both security layers, reassembles
// segmented access messages, and maintains per-SRC SeqAuth replay state.
class MeshMonitor {
public:
    MeshMonitor(AesEcbCallback aes,
                std::vector<SubnetConfig> subnets,
                std::vector<DeviceKeyEntry> device_keys = {},
                MonitorOptions options = {});

    MeshStatus initialization_status() const noexcept;

    PacketVerdict process(ByteSpan pdu);
    std::vector<PacketVerdict> process_sequence(const std::vector<Bytes>& pdus);

    SeqAuthReplayEngine& replay_engine() noexcept;
    const SeqAuthReplayEngine& replay_engine() const noexcept;
    SegmentReassembler& reassembler() noexcept;
    const SegmentReassembler& reassembler() const noexcept;
    void reset_state();

private:
    struct SubnetRuntime {
        SubnetConfig config;
        NetKeyMaterial net_material;
        std::vector<Byte> app_aids;
    };

    PacketVerdict reject(MeshStatus status, std::string message) const;
    const AesKey* find_application_key(const SubnetRuntime& subnet, Byte aid) const;
    const AesKey* find_device_key(std::uint16_t source) const;

    AesEcbCallback aes_;
    std::vector<SubnetRuntime> subnets_;
    std::vector<DeviceKeyEntry> device_keys_;
    MonitorOptions options_;
    SeqAuthReplayEngine replay_;
    SegmentReassembler reassembler_;
    MeshStatus initialization_status_ = MeshStatus::Ok;
};

} // namespace gsb::mesh
