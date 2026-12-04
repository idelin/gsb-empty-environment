#pragma once

#include "gsb/mesh/ccm.hpp"

#include <array>
#include <map>

namespace gsb::mesh {

struct TransportHeader {
    bool segmented = false;
    bool application_key = false; // AKF
    Byte aid = 0;
    bool szmic = false;
    std::uint16_t seq_zero = 0;
    Byte segment_offset = 0; // SegO, 5 bits
    Byte segment_last = 0;   // SegN, 5 bits
    std::size_t trans_mic_length = kTransMicShortSize;
    ByteSpan payload;
};

MeshStatus parse_transport_pdu(ByteSpan transport_pdu, TransportHeader& header);

Bytes make_unsegmented_transport_header(bool application_key, Byte aid);
Bytes make_segment_transport_header(bool application_key, Byte aid, bool szmic,
                                   std::uint16_t seq_zero,
                                   Byte segment_offset, Byte segment_last);

struct SegmentTransactionKey {
    std::uint16_t source = 0;
    std::uint16_t destination = 0;
    bool application_key = false;
    Byte aid = 0;
    std::uint16_t seq_zero = 0;

    bool operator<(const SegmentTransactionKey& other) const;
};

struct SegmentTransaction {
    bool szmic = false;
    Byte segment_last = 0;
    std::array<bool, 32> received{};
    std::array<Bytes, 32> chunks;
    std::size_t received_count = 0;
};

// Stateful lower-transport reassembly. Identical retransmitted chunks are
// idempotent; the same offset with different bytes or changed SegN/SZMIC is
// reported as SegmentConflict.
class SegmentReassembler {
public:
    MeshStatus ingest(const SegmentTransactionKey& key,
                      const TransportHeader& header,
                      ByteSpan chunk,
                      Bytes& assembled);

    bool erase(const SegmentTransactionKey& key);
    void clear();
    std::size_t transaction_count() const noexcept;
    const SegmentTransaction* find(const SegmentTransactionKey& key) const;

private:
    std::map<SegmentTransactionKey, SegmentTransaction> transactions_;
};

struct VerifiedAccessMessage {
    bool segmented = false;
    bool application_key = false;
    Byte aid = 0;
    bool szmic = false;
    std::uint16_t seq_zero = 0;
    std::uint32_t access_sequence = 0;
    std::uint16_t source = 0;
    std::uint16_t destination = 0;
    std::uint32_t iv_index = 0;
    Bytes access_pdu;
    Bytes trans_mic;
};

// Verifies the reassembled or unsegmented Upper Transport PDU, whose tail is
// the TransMIC. The CCM tag is checked in constant time.
MeshStatus verify_upper_access(const AesEcbCallback& aes,
                               const AesKey& key,
                               const Nonce13& nonce,
                               ByteSpan upper_transport_pdu,
                               std::size_t trans_mic_length,
                               VerifiedAccessMessage& message);

} // namespace gsb::mesh
