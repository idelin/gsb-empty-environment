#include "isa100/wire_codec.hpp"

namespace isa100::wire {

Byte make_meta(Layer layer, FrameClass frame_class) {
    return static_cast<Byte>((static_cast<unsigned>(layer) << 4) |
                             (static_cast<unsigned>(frame_class) & 0x0Fu));
}

Bytes build_core_header(const NonceContext& identity, FrameClass frame_class) {
    Bytes header(kCoreHeaderBytes, 0);
    header[kVersionOffset] = kFrameFormatVersion;
    header[kMetaOffset] = make_meta(identity.layer, frame_class);
    put_be16(header.data() + kSubnetOffset, identity.subnet_id);
    put_be16(header.data() + kShortOffset, identity.source_short);
    for (std::size_t i = 0; i < 8; ++i) {
        header[kEuiOffset + i] = identity.eui64[i];
    }
    const std::array<Byte, 5> timing = encode_timing_block(identity);
    for (std::size_t i = 0; i < 5; ++i) {
        header[kTimingOffset + i] = timing[i];
    }
    return header;
}

Result<ParsedCoreHeader> parse_core_header(ByteSpan frame) {
    if (frame.size() < kCoreHeaderBytes) {
        return Result<ParsedCoreHeader>(
            Status::failure(ErrorCode::TruncatedFrame, "core header is truncated"));
    }
    if (frame[kVersionOffset] != kFrameFormatVersion) {
        return Result<ParsedCoreHeader>(
            Status::failure(ErrorCode::MalformedFrame, "unsupported frame format version"));
    }

    const Byte meta = frame[kMetaOffset];
    const unsigned layer_nibble = (meta >> 4) & 0x0Fu;
    const unsigned class_nibble = meta & 0x0Fu;
    if (layer_nibble > 1) {
        return Result<ParsedCoreHeader>(
            Status::failure(ErrorCode::MalformedFrame, "unknown security layer nibble"));
    }
    if (class_nibble > static_cast<unsigned>(FrameClass::GenericData)) {
        return Result<ParsedCoreHeader>(
            Status::failure(ErrorCode::MalformedFrame, "unknown frame class nibble"));
    }

    ParsedCoreHeader parsed;
    parsed.layer = static_cast<Layer>(layer_nibble);
    parsed.frame_class = static_cast<FrameClass>(class_nibble);
    parsed.identity.layer = parsed.layer;
    parsed.identity.subnet_id = get_be16(frame.data() + kSubnetOffset);
    parsed.identity.source_short = get_be16(frame.data() + kShortOffset);
    for (std::size_t i = 0; i < 8; ++i) {
        parsed.identity.eui64[i] = frame[kEuiOffset + i];
    }

    const Byte* timing = frame.data() + kTimingOffset;
    if (parsed.layer == Layer::DataLink) {
        parsed.identity.asn = get_be40(timing);
    } else {
        if (timing[0] != kTransportTimingMarker) {
            return Result<ParsedCoreHeader>(
                Status::failure(ErrorCode::MalformedFrame,
                                "transport timing block has invalid domain marker"));
        }
        parsed.identity.time_counter = get_be32(timing + 1);
    }

    const Status context_status = validate_nonce_context(parsed.identity);
    if (!context_status.ok()) {
        return Result<ParsedCoreHeader>(context_status);
    }
    return Result<ParsedCoreHeader>(std::move(parsed));
}

} // namespace isa100::wire
