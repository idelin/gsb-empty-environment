#include "gsb/mesh/transport.hpp"

#include <algorithm>
#include <cstring>

namespace gsb::mesh {

namespace {

constexpr std::size_t kMaxReassembledBytes = 4096;

bool bytes_equal(ByteSpan left, ByteSpan right) {
    if (left.size() != right.size()) {
        return false;
    }
    return std::memcmp(left.data(), right.data(), left.size()) == 0;
}

} // namespace

bool SegmentTransactionKey::operator<(const SegmentTransactionKey& other) const {
    if (source != other.source) return source < other.source;
    if (destination != other.destination) return destination < other.destination;
    if (application_key != other.application_key) {
        return application_key < other.application_key;
    }
    if (aid != other.aid) return aid < other.aid;
    return seq_zero < other.seq_zero;
}

MeshStatus parse_transport_pdu(ByteSpan transport_pdu, TransportHeader& header) {
    header = TransportHeader{};
    if (transport_pdu.empty()) {
        return MeshStatus::InvalidTransportHeader;
    }

    const Byte first = transport_pdu[0];
    header.segmented = (first & 0x80u) != 0;
    header.application_key = (first & 0x40u) != 0;
    header.aid = static_cast<Byte>(first & 0x3Fu);

    if (!header.application_key && header.aid != 0x00u) {
        return MeshStatus::InvalidAid;
    }

    if (!header.segmented) {
        if (transport_pdu.size() < 1 + kTransMicShortSize + 1) {
            return MeshStatus::PduTooShort;
        }
        header.trans_mic_length = kTransMicShortSize;
        header.payload = transport_pdu.subspan(1);
        return MeshStatus::Ok;
    }

    if (transport_pdu.size() < 4) {
        return MeshStatus::PduTooShort;
    }

    header.szmic = (transport_pdu[1] & 0x80u) != 0;
    header.seq_zero = static_cast<std::uint16_t>(
        ((static_cast<std::uint16_t>(transport_pdu[1] & 0x7Fu) << 6) |
         ((transport_pdu[2] >> 2) & 0x3Fu)));
    header.segment_offset = static_cast<Byte>(
        (((transport_pdu[2] & 0x03u) << 3) | ((transport_pdu[3] >> 5) & 0x07u)));
    header.segment_last = static_cast<Byte>(transport_pdu[3] & 0x1Fu);
    header.trans_mic_length = header.szmic ? kTransMicLongSize : kTransMicShortSize;
    header.payload = transport_pdu.subspan(4);

    if (header.segment_offset > header.segment_last) {
        return MeshStatus::SegmentOffsetOutOfRange;
    }
    if (header.payload.empty()) {
        return MeshStatus::InvalidSegmentHeader;
    }
    if (header.segment_last == 0 &&
        header.payload.size() < header.trans_mic_length + 1) {
        return MeshStatus::PduTooShort;
    }

    return MeshStatus::Ok;
}

Bytes make_unsegmented_transport_header(bool application_key, Byte aid) {
    Bytes header(1);
    header[0] = static_cast<Byte>((application_key ? 0x40u : 0x00u) |
                                 (aid & 0x3Fu));
    return header;
}

Bytes make_segment_transport_header(bool application_key, Byte aid, bool szmic,
                                   std::uint16_t seq_zero,
                                   Byte segment_offset, Byte segment_last) {
    Bytes header(4);
    header[0] = static_cast<Byte>(0x80u |
                                 (application_key ? 0x40u : 0x00u) |
                                 (aid & 0x3Fu));
    header[1] = static_cast<Byte>((szmic ? 0x80u : 0x00u) |
                                  ((seq_zero >> 6) & 0x7Fu));
    header[2] = static_cast<Byte>(((seq_zero & 0x3Fu) << 2) |
                                 ((segment_offset >> 3) & 0x03u));
    header[3] = static_cast<Byte>(((segment_offset & 0x07u) << 5) |
                                 (segment_last & 0x1Fu));
    return header;
}

MeshStatus SegmentReassembler::ingest(const SegmentTransactionKey& key,
                                      const TransportHeader& header,
                                      ByteSpan chunk,
                                      Bytes& assembled) {
    assembled.clear();
    if (!header.segmented) {
        return MeshStatus::InvalidTransportHeader;
    }
    if (header.segment_offset > header.segment_last || header.segment_last > 31) {
        return MeshStatus::SegmentOffsetOutOfRange;
    }

    SegmentTransaction& transaction = transactions_[key];
    if (transaction.received_count == 0) {
        transaction.szmic = header.szmic;
        transaction.segment_last = header.segment_last;
    } else if (transaction.segment_last != header.segment_last ||
               transaction.szmic != header.szmic) {
        return MeshStatus::SegmentConflict;
    }

    const std::size_t index = header.segment_offset;
    if (transaction.received[index]) {
        if (!bytes_equal(ByteSpan(transaction.chunks[index]), chunk)) {
            return MeshStatus::SegmentConflict;
        }
    } else {
        transaction.chunks[index].assign(chunk.begin(), chunk.end());
        transaction.received[index] = true;
        ++transaction.received_count;
    }

    for (std::size_t i = 0; i <= header.segment_last; ++i) {
        if (!transaction.received[i]) {
            return MeshStatus::SegmentIncomplete;
        }
    }

    std::size_t total = 0;
    for (std::size_t i = 0; i <= header.segment_last; ++i) {
        total += transaction.chunks[i].size();
    }
    if (total > kMaxReassembledBytes) {
        return MeshStatus::PduTooLong;
    }

    assembled.reserve(total);
    for (std::size_t i = 0; i <= header.segment_last; ++i) {
        assembled.insert(assembled.end(), transaction.chunks[i].begin(),
                         transaction.chunks[i].end());
    }
    return MeshStatus::Ok;
}

bool SegmentReassembler::erase(const SegmentTransactionKey& key) {
    return transactions_.erase(key) != 0;
}

void SegmentReassembler::clear() {
    transactions_.clear();
}

std::size_t SegmentReassembler::transaction_count() const noexcept {
    return transactions_.size();
}

const SegmentTransaction* SegmentReassembler::find(
    const SegmentTransactionKey& key) const {
    auto it = transactions_.find(key);
    return it == transactions_.end() ? nullptr : &it->second;
}

MeshStatus verify_upper_access(const AesEcbCallback& aes,
                               const AesKey& key,
                               const Nonce13& nonce,
                               ByteSpan upper_transport_pdu,
                               std::size_t trans_mic_length,
                               VerifiedAccessMessage& message) {
    if (trans_mic_length != kTransMicShortSize &&
        trans_mic_length != kTransMicLongSize) {
        return MeshStatus::InvalidArgument;
    }
    if (upper_transport_pdu.size() <= trans_mic_length) {
        return MeshStatus::PduTooShort;
    }

    ByteSpan ciphertext = upper_transport_pdu.subspan(
        0, upper_transport_pdu.size() - trans_mic_length);
    ByteSpan trans_mic = upper_transport_pdu.subspan(
        upper_transport_pdu.size() - trans_mic_length, trans_mic_length);

    Bytes access_pdu;
    MeshStatus status = ccm_open(aes, key, nonce, ciphertext, ByteSpan{},
                                 trans_mic, access_pdu);
    if (status == MeshStatus::MicMismatch) {
        return MeshStatus::TransMicMismatch;
    }
    if (status != MeshStatus::Ok) {
        return status;
    }

    message.access_pdu = std::move(access_pdu);
    message.trans_mic.assign(trans_mic.begin(), trans_mic.end());
    return MeshStatus::Ok;
}

} // namespace gsb::mesh
