#pragma once

#include "gsb/mesh/ccm.hpp"
#include "gsb/mesh/kdf.hpp"

namespace gsb::mesh {

struct IvWindowPolicy {
    std::uint32_t current_iv_index = 0;
    // During an IV Update transition the immediately preceding IV Index may
    // still be accepted. It is never valid at current_iv_index == 0 because
    // that would require IV Index underflow.
    bool accept_previous_iv = false;
};

MeshStatus resolve_packet_iv(Byte ivi,
                             const IvWindowPolicy& policy,
                             std::uint32_t& iv_pkt,
                             bool& previous_era);

struct NetworkPduInfo {
    Byte ivi = 0;
    Byte nid = 0;
    bool ctl = false;
    Byte ttl = 0;
    std::uint32_t sequence = 0;
    std::uint16_t source = 0;
    std::uint16_t destination = 0;
    std::uint32_t iv_index = 0;
    bool previous_iv_era = false;
    std::size_t net_mic_length = kNetMicShortSize;

    Bytes deobfuscated_header;
    Bytes network_plaintext; // DST || TransportPDU
    Bytes transport_pdu;     // NetworkPlaintext without the two DST octets
    Bytes net_mic;
};

// Decodes and authenticates one raw Network PDU using one derived subnet
// material set. The caller is responsible for NID/key-domain selection.
MeshStatus decode_network_pdu(const AesEcbCallback& aes,
                              ByteSpan pdu,
                              const NetKeyMaterial& material,
                              const IvWindowPolicy& iv_policy,
                              NetworkPduInfo& info);

struct NetworkSealFields {
    bool ctl = false;
    Byte ttl = 4;
    std::uint32_t sequence = 1;
    std::uint16_t source = 0x1201;
    std::uint16_t destination = 0x0002;
    std::uint32_t iv_index = 0x12345678u;
    ByteSpan transport_pdu;
};

// Test/host helper that performs the canonical network encryption and header
// obfuscation sequence. The resulting bytes are a wire-ready Network PDU.
MeshStatus seal_network_pdu(const AesEcbCallback& aes,
                            const NetKeyMaterial& material,
                            const NetworkSealFields& fields,
                            Bytes& pdu);

} // namespace gsb::mesh
