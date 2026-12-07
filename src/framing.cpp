#include "eap_ikev2/framing.hpp"

#include "eap_ikev2/ike.hpp"

namespace eap_ikev2 {

ParsedEapFrame parseEapMethodFrame(const Bytes& packet, std::size_t integrityTagLength) {
    if (packet.size() < 6) {
        throw EngineError(ErrorCode::InvalidEapFrame, "EAP-IKEv2 frame is shorter than its fixed header");
    }
    ParsedEapFrame parsed;
    parsed.code = packet[0];
    parsed.identifier = packet[1];
    parsed.eapLength = loadBe16(packet.data() + 2);
    parsed.type = packet[4];
    parsed.flags = packet[5];

    if (parsed.eapLength < 6 || parsed.eapLength != packet.size()) {
        throw EngineError(ErrorCode::LengthOverflow, "EAP Length does not match received frame size");
    }
    if (parsed.type != EAP_TYPE_IKEV2) {
        throw EngineError(ErrorCode::UnsupportedEapType, "EAP Type is not EAP-IKEv2 (49)");
    }
    if (parsed.code != EAP_CODE_REQUEST && parsed.code != EAP_CODE_RESPONSE) {
        throw EngineError(ErrorCode::UnsupportedEapCode, "method frame must be an EAP Request or Response");
    }

    std::size_t offset = 6;
    if ((parsed.flags & EAP_IKEV2_FLAG_LENGTH_INCLUDED) != 0) {
        if (packet.size() - offset < 4) {
            throw EngineError(ErrorCode::TruncatedFrame, "L flag set but Message Length is missing");
        }
        parsed.hasMessageLength = true;
        parsed.messageLength = loadBe32(packet.data() + offset);
        offset += 4;
        if (parsed.messageLength < IKE_HEADER_LENGTH) {
            throw EngineError(ErrorCode::LengthOverflow, "declared IKE message length is below IKE header size");
        }
    }

    std::size_t dataEnd = packet.size();
    if ((parsed.flags & EAP_IKEV2_FLAG_ICV_INCLUDED) != 0) {
        if (packet.size() - offset < integrityTagLength) {
            throw EngineError(ErrorCode::TruncatedFrame, "I flag set but Integrity Checksum Data is truncated");
        }
        parsed.icvOffset = packet.size() - integrityTagLength;
        parsed.icv.assign(packet.begin() + parsed.icvOffset, packet.end());
        dataEnd = parsed.icvOffset;
        if (dataEnd < offset) {
            throw EngineError(ErrorCode::TruncatedFrame, "EAP ICV overlaps method header");
        }
    }

    parsed.chunkOffset = offset;
    parsed.chunkSize = dataEnd - offset;
    parsed.chunk.assign(packet.begin() + offset, packet.begin() + dataEnd);
    parsed.fragmentAck = parsed.flags == 0 && !parsed.hasMessageLength &&
                         parsed.icv.empty() && parsed.chunk.empty();
    return parsed;
}

EapResultFrame parseEapResultFrame(const Bytes& packet) {
    if (packet.size() != 4) {
        throw EngineError(ErrorCode::InvalidEapFrame, "EAP Result frame must be exactly four octets");
    }
    EapResultFrame result{packet[0], packet[1]};
    if (loadBe16(packet.data() + 2) != 4) {
        throw EngineError(ErrorCode::InvalidEapFrame, "EAP Result Length must be four");
    }
    if (result.code != EAP_CODE_SUCCESS && result.code != EAP_CODE_FAILURE) {
        throw EngineError(ErrorCode::UnsupportedEapCode, "expected EAP-Success or EAP-Failure");
    }
    return result;
}

Bytes encodeEapResultFrame(std::uint8_t code, std::uint8_t identifier) {
    Writer writer(4);
    writer.writeU8(code);
    writer.writeU8(identifier);
    writer.writeBe16(4);
    return writer.take();
}

Bytes encodeEapMethodFrame(std::uint8_t code, std::uint8_t identifier, std::uint8_t flags,
                           const Bytes& chunk,
                           const std::optional<std::uint32_t>& totalMessageLength,
                           const Bytes& icv) {
    if ((flags & EAP_IKEV2_FLAG_LENGTH_INCLUDED) != 0) {
        if (!totalMessageLength.has_value()) {
            throw EngineError(ErrorCode::ConfigurationError, "L flag requires total message length");
        }
    }
    if ((flags & EAP_IKEV2_FLAG_ICV_INCLUDED) != 0 && icv.size() != IKE_INTEGRITY_TAG_LENGTH) {
        throw EngineError(ErrorCode::ConfigurationError, "EAP ICV must be a truncated HMAC-SHA256 tag");
    }

    Writer writer(6 + (totalMessageLength.has_value() ? 4 : 0) + chunk.size() + icv.size());
    writer.writeU8(code);
    writer.writeU8(identifier);
    writer.writeBe16(0);
    writer.writeU8(EAP_TYPE_IKEV2);
    writer.writeU8(flags);
    if ((flags & EAP_IKEV2_FLAG_LENGTH_INCLUDED) != 0) writer.writeBe32(*totalMessageLength);
    writer.writeBytes(chunk);
    if ((flags & EAP_IKEV2_FLAG_ICV_INCLUDED) != 0) writer.writeBytes(icv);

    Bytes packet = writer.take();
    storeBe16(packet.data() + 2, static_cast<std::uint16_t>(packet.size()));
    return packet;
}

Bytes encodeFragmentAck(std::uint8_t code, std::uint8_t identifier) {
    return encodeEapMethodFrame(code, identifier, 0, Bytes{});
}

void FragmentReassembler::reset() {
    active_ = false;
    totalLength_ = 0;
    fragmentCount_ = 0;
    assembled_.clear();
}

Bytes FragmentReassembler::accept(const ParsedEapFrame& frame,
                                  std::uint32_t maximumTotalLength,
                                  std::uint32_t maximumFragmentCount) {
    bool more = (frame.flags & EAP_IKEV2_FLAG_MORE_FRAGMENTS) != 0;

    if (!active_ && !more) {
        if (frame.hasMessageLength && frame.messageLength != frame.chunk.size()) {
            throw EngineError(ErrorCode::LengthOverflow,
                              "Message Length does not match unfragmented EAP-IKEv2 payload");
        }
        if (frame.chunk.size() > maximumTotalLength) {
            throw EngineError(ErrorCode::LengthOverflow, "EAP-IKEv2 message exceeds configured maximum");
        }
        return frame.chunk;
    }

    if (!active_) {
        if (!frame.hasMessageLength) {
            throw EngineError(ErrorCode::FragmentProtocol,
                              "first fragmented EAP-IKEv2 fragment must set L and Message Length");
        }
        totalLength_ = frame.messageLength;
        if (totalLength_ < IKE_HEADER_LENGTH || totalLength_ > maximumTotalLength) {
            throw EngineError(ErrorCode::LengthOverflow, "fragmented EAP-IKEv2 total length is invalid");
        }
        active_ = true;
        fragmentCount_ = 1;
        assembled_.reserve(totalLength_);
    } else {
        if (frame.hasMessageLength && frame.messageLength != totalLength_) {
            throw EngineError(ErrorCode::FragmentProtocol,
                              "fragment stream changed declared Message Length (interleaving/injection)");
        }
        ++fragmentCount_;
        if (fragmentCount_ > maximumFragmentCount) {
            throw EngineError(ErrorCode::FragmentProtocol, "fragment count exceeds configured limit");
        }
    }

    if (frame.chunk.empty()) {
        throw EngineError(ErrorCode::FragmentProtocol, "fragment data is empty");
    }
    if (assembled_.size() + frame.chunk.size() > totalLength_) {
        throw EngineError(ErrorCode::LengthOverflow, "fragment concatenation exceeds declared Message Length");
    }
    assembled_.insert(assembled_.end(), frame.chunk.begin(), frame.chunk.end());

    if (more) {
        if (assembled_.size() == totalLength_) {
            throw EngineError(ErrorCode::FragmentProtocol, "M flag remains set after total length was reached");
        }
        return Bytes{};
    }

    if (assembled_.size() != totalLength_) {
        throw EngineError(ErrorCode::FragmentProtocol, "final fragment ended before declared Message Length");
    }
    Bytes complete = std::move(assembled_);
    reset();
    return complete;
}

EapFragmentSender::EapFragmentSender(Bytes message, std::size_t chunkBytes)
    : message_(std::move(message)), chunkBytes_(chunkBytes) {
    if (message_.empty()) throw EngineError(ErrorCode::ConfigurationError, "cannot fragment an empty IKE message");
    if (chunkBytes_ < 16) throw EngineError(ErrorCode::ConfigurationError, "fragment chunk size is too small");
    if (message_.size() > UINT32_MAX) throw EngineError(ErrorCode::LengthOverflow, "IKE message too large for Message Length");
}

EapFragmentSender::Fragment EapFragmentSender::buildNext(std::uint8_t code, std::uint8_t identifier,
                                                         const Bytes* integrityKey) {
    if (finished()) throw EngineError(ErrorCode::InvalidState, "no EAP fragment remains to send");

    std::size_t available = message_.size() - offset_;
    std::size_t chunkSize = std::min(chunkBytes_, available);
    bool more = offset_ + chunkSize < message_.size();
    bool first = offset_ == 0;
    Bytes chunk(message_.begin() + static_cast<std::ptrdiff_t>(offset_),
                message_.begin() + static_cast<std::ptrdiff_t>(offset_ + chunkSize));

    std::uint8_t flags = 0;
    std::optional<std::uint32_t> totalLength;
    if (more) flags |= EAP_IKEV2_FLAG_MORE_FRAGMENTS;
    if (first) {
        // Advertise the canonical total on the first fragment for allocation and consistency.
        flags |= EAP_IKEV2_FLAG_LENGTH_INCLUDED;
        totalLength = static_cast<std::uint32_t>(message_.size());
    }

    if (integrityKey != nullptr) {
        flags |= EAP_IKEV2_FLAG_ICV_INCLUDED;
        std::size_t lengthFieldBytes = first ? 4 : 0;
        Writer prefixWriter(6 + lengthFieldBytes + chunk.size() + IKE_INTEGRITY_TAG_LENGTH);
        prefixWriter.writeU8(code);
        prefixWriter.writeU8(identifier);
        prefixWriter.writeBe16(static_cast<std::uint16_t>(
            6 + lengthFieldBytes + chunk.size() + IKE_INTEGRITY_TAG_LENGTH));
        prefixWriter.writeU8(EAP_TYPE_IKEV2);
        prefixWriter.writeU8(flags);
        if (first) prefixWriter.writeBe32(*totalLength);
        prefixWriter.writeBytes(chunk);
        Bytes prefix = prefixWriter.take();
        Bytes tag = hmacSha256(*integrityKey, prefix);
        prefix.insert(prefix.end(), tag.begin(), tag.begin() + IKE_INTEGRITY_TAG_LENGTH);
        offset_ += chunkSize;
        return Fragment{std::move(prefix), more, first};
    }

    Bytes packet = encodeEapMethodFrame(code, identifier, flags, chunk, totalLength, Bytes{});
    offset_ += chunkSize;
    return Fragment{std::move(packet), more, first};
}

} // namespace eap_ikev2
