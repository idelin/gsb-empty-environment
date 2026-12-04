#pragma once

#include "test_helpers.hpp"

#include <vector>

namespace gsb::mesh::test_support {

struct MeshTestKeys {
    AesKey net_a{};
    NetKeyMaterial net_a_material{};
    AesKey net_b{};
    NetKeyMaterial net_b_material{};

    AesKey app_a{};
    Byte app_a_aid = 0;
    AesKey app_b{};
    Byte app_b_aid = 0;
    AesKey dev_key{};

    std::uint16_t source = 0x1201;
    std::uint16_t destination = 0x0002;
    std::uint32_t iv_index = 0x58437af2u;
};

inline MeshTestKeys make_mesh_test_keys(const AesEcbCallback& aes) {
    MeshTestKeys keys;
    keys.net_a = hex_key("00112233445566778899aabbccddee01");
    keys.net_b = hex_key("00112233445566778899aabbccddee02");
    keys.app_a = hex_key("aabbccddeeff00112233445566778899");
    keys.app_b = hex_key("99887766554433221100ffeeddccbbaa");
    keys.dev_key = hex_key("0123456789abcdef0123456789abcdef");

    MeshStatus status = derive_primary_network_material(aes, keys.net_a,
                                                       keys.net_a_material);
    if (status != MeshStatus::Ok) return keys;
    status = derive_primary_network_material(aes, keys.net_b,
                                             keys.net_b_material);
    if (status != MeshStatus::Ok) return keys;
    status = derive_k4_aid(aes, keys.app_a, keys.app_a_aid);
    if (status != MeshStatus::Ok) return keys;
    status = derive_k4_aid(aes, keys.app_b, keys.app_b_aid);
    return keys;
}

struct SinglePacketSpec {
    std::uint32_t sequence = 0x000100u;
    std::uint32_t iv_index = 0x58437af2u;
    std::uint16_t source = 0x1201;
    std::uint16_t destination = 0x0002;
    Byte ttl = 5;
    bool ctl = false;
    bool use_device_key = false;
    const AesKey* app_key = nullptr;
    Byte aid = 0;
    Bytes access_pdu = hex_bytes("820101020304");
    bool corrupt_trans_mic = false;
    const NetKeyMaterial* network_material = nullptr;
};

struct BuiltSinglePacket {
    Bytes pdu;
    Bytes access_pdu;
    Bytes trans_mic;
    Byte aid = 0;
};

inline BuiltSinglePacket build_unsegmented_packet(const AesEcbCallback& aes,
                                                 const MeshTestKeys& keys,
                                                 const SinglePacketSpec& spec) {
    BuiltSinglePacket built;
    built.access_pdu = spec.access_pdu;

    const AesKey& transport_key = spec.use_device_key
                                     ? keys.dev_key
                                     : (spec.app_key != nullptr ? *spec.app_key
                                                                 : keys.app_a);
    built.aid = spec.use_device_key ? 0x00 : (spec.aid != 0 ? spec.aid : keys.app_a_aid);

    const Nonce13 app_nonce = make_application_nonce(
        false, spec.sequence, spec.source, spec.destination, spec.iv_index);
    Bytes encrypted_access;
    Bytes trans_mic;
    MeshStatus status = ccm_seal(aes, transport_key, app_nonce,
                                 ByteSpan(built.access_pdu), ByteSpan{}, 4,
                                 encrypted_access, trans_mic);
    if (status != MeshStatus::Ok) return built;

    if (spec.corrupt_trans_mic && !trans_mic.empty()) {
        trans_mic[0] ^= 0x01u;
    }
    built.trans_mic = trans_mic;

    Bytes upper_transport;
    upper_transport.insert(upper_transport.end(), encrypted_access.begin(),
                           encrypted_access.end());
    upper_transport.insert(upper_transport.end(), trans_mic.begin(),
                           trans_mic.end());

    Bytes transport_pdu =
        make_unsegmented_transport_header(!spec.use_device_key, built.aid);
    transport_pdu.insert(transport_pdu.end(), upper_transport.begin(),
                         upper_transport.end());

    const NetKeyMaterial& network_material =
        spec.network_material != nullptr ? *spec.network_material
                                        : keys.net_a_material;
    NetworkSealFields network_fields;
    network_fields.ctl = spec.ctl;
    network_fields.ttl = spec.ttl;
    network_fields.sequence = spec.sequence;
    network_fields.source = spec.source;
    network_fields.destination = spec.destination;
    network_fields.iv_index = spec.iv_index;
    network_fields.transport_pdu = ByteSpan(transport_pdu);

    status = seal_network_pdu(aes, network_material, network_fields, built.pdu);
    return built;
}

struct SegmentPacketSpec {
    std::uint32_t first_sequence = 0x645849u;
    std::uint32_t iv_index = 0x58437af2u;
    std::uint16_t source = 0x1201;
    std::uint16_t destination = 0x0002;
    Byte ttl = 5;
    bool long_trans_mic = false;
    const AesKey* app_key = nullptr;
    Byte aid = 0;
    Bytes access_pdu =
        hex_bytes("82020102030405060708090a0b0c0d0e0f101112131415161718192021");
    bool corrupt_trans_mic = false;
    const NetKeyMaterial* network_material = nullptr;
};

struct BuiltSegmentedMessage {
    std::vector<Bytes> segments;
    Bytes access_pdu;
    std::uint16_t seq_zero = 0;
    Byte segment_last = 0;
    std::size_t trans_mic_length = 4;
};

inline BuiltSegmentedMessage build_segmented_packets(
    const AesEcbCallback& aes, const MeshTestKeys& keys,
    const SegmentPacketSpec& spec) {
    BuiltSegmentedMessage result;
    result.access_pdu = spec.access_pdu;
    result.trans_mic_length = spec.long_trans_mic ? 8 : 4;
    const AesKey& app_key = spec.app_key != nullptr ? *spec.app_key : keys.app_a;
    const Byte aid = spec.aid != 0 ? spec.aid : keys.app_a_aid;
    result.seq_zero = static_cast<std::uint16_t>(spec.first_sequence & 0x1FFFu);

    const Nonce13 app_nonce = make_application_nonce(
        spec.long_trans_mic, spec.first_sequence, spec.source,
        spec.destination, spec.iv_index);
    Bytes encrypted_access;
    Bytes trans_mic;
    MeshStatus status = ccm_seal(aes, app_key, app_nonce,
                                 ByteSpan(result.access_pdu), ByteSpan{},
                                 result.trans_mic_length, encrypted_access,
                                 trans_mic);
    if (status != MeshStatus::Ok) return result;
    if (spec.corrupt_trans_mic && !trans_mic.empty()) {
        trans_mic[0] ^= 0x01u;
    }

    Bytes upper_transport;
    upper_transport.insert(upper_transport.end(), encrypted_access.begin(),
                           encrypted_access.end());
    upper_transport.insert(upper_transport.end(), trans_mic.begin(),
                           trans_mic.end());

    constexpr std::size_t kChunkSize = 12;
    std::vector<Bytes> chunks;
    for (std::size_t offset = 0; offset < upper_transport.size();
         offset += kChunkSize) {
        const std::size_t count =
            std::min(kChunkSize, upper_transport.size() - offset);
        chunks.emplace_back(upper_transport.begin() + offset,
                            upper_transport.begin() + offset + count);
    }
    result.segment_last = static_cast<Byte>(chunks.size() - 1);

    const NetKeyMaterial& network_material =
        spec.network_material != nullptr ? *spec.network_material
                                        : keys.net_a_material;

    for (Byte segment_offset = 0;
         segment_offset <= result.segment_last; ++segment_offset) {
        Bytes transport_pdu = make_segment_transport_header(
            true, aid, spec.long_trans_mic, result.seq_zero, segment_offset,
            result.segment_last);
        transport_pdu.insert(transport_pdu.end(),
                             chunks[segment_offset].begin(),
                             chunks[segment_offset].end());

        NetworkSealFields network_fields;
        network_fields.ttl = spec.ttl;
        network_fields.sequence =
            (spec.first_sequence + segment_offset) & 0xFFFFFFu;
        network_fields.source = spec.source;
        network_fields.destination = spec.destination;
        network_fields.iv_index = spec.iv_index;
        network_fields.transport_pdu = ByteSpan(transport_pdu);

        Bytes pdu;
        status = seal_network_pdu(aes, network_material, network_fields, pdu);
        if (status != MeshStatus::Ok) {
            result.segments.clear();
            return result;
        }
        result.segments.push_back(std::move(pdu));
    }
    return result;
}

inline SubnetConfig make_test_subnet_a(const MeshTestKeys& keys,
                                       std::uint32_t iv_index,
                                       bool accept_previous = false) {
    SubnetConfig config;
    config.name = "subnet-a";
    config.net_key = keys.net_a;
    config.iv_index = iv_index;
    config.accept_previous_iv = accept_previous;
    config.app_keys.push_back({"app-a", keys.app_a});
    return config;
}

inline SubnetConfig make_test_subnet_b(const MeshTestKeys& keys,
                                       std::uint32_t iv_index,
                                       bool accept_previous = false) {
    SubnetConfig config;
    config.name = "subnet-b";
    config.net_key = keys.net_b;
    config.iv_index = iv_index;
    config.accept_previous_iv = accept_previous;
    config.app_keys.push_back({"app-b", keys.app_b});
    return config;
}

} // namespace gsb::mesh::test_support
