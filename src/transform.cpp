#include "smb311/transform.hpp"

#include "smb311/negotiate.hpp"

#include <limits>

namespace smb311 {

WireFrameKind classify_wire_frame(ByteSpan payload) noexcept {
    if (payload.size < 4U) {
        return WireFrameKind::unknown;
    }
    if (load_le32(payload.data) == kSmb2ProtocolId) {
        return WireFrameKind::plaintext_smb2;
    }
    if (load_le32(payload.data) == kTransformProtocolId) {
        return WireFrameKind::encrypted_smb2;
    }
    if (load_le32(payload.data) == kCompressionTransformProtocolId) {
        return WireFrameKind::compressed_smb2;
    }
    return WireFrameKind::unknown;
}

Result<TransformHeader> parse_transform_header(ByteSpan payload) {
    if (payload.size < kTransformHeaderSize) {
        return make_error(ErrorCode::truncated, payload.size,
                          "SMB2 transform header is shorter than 52 bytes");
    }
    if (load_le32(payload.data) != kTransformProtocolId) {
        return make_error(ErrorCode::invalid_magic, 0,
                          "transform protocol magic must be FD 53 4D 42");
    }

    TransformHeader header{};
    for (std::size_t index = 0; index < header.signature.size(); ++index) {
        header.signature[index] = payload.data[4U + index];
    }
    for (std::size_t index = 0; index < header.nonce.size(); ++index) {
        header.nonce[index] = payload.data[20U + index];
    }
    header.original_message_size = load_le32(payload.data + 36U);
    header.reserved = load_le16(payload.data + 40U);
    header.flags = load_le16(payload.data + 42U);
    header.session_id = load_le64(payload.data + 44U);
    return header;
}

Result<TransformFrame> parse_transform_frame(
    ByteSpan payload,
    const TransformParseOptions& options) {
    auto header_result = parse_transform_header(payload);
    if (!header_result) {
        return header_result.error();
    }
    const TransformHeader header = header_result.value();

    if (header.reserved != 0U) {
        return make_error(ErrorCode::invalid_reserved_field, 40,
                          "SMB2 transform Reserved must be zero");
    }
    if (header.flags != kTransformFlagEncrypted) {
        return make_error(ErrorCode::invalid_transform_flags, 42,
                          "SMB2 transform Flags must be exactly 0x0001");
    }
    if (header.original_message_size < kSmb2HeaderSize) {
        return make_error(ErrorCode::invalid_context, 36,
                          "encrypted original message is smaller than an SMB2 header");
    }
    if (static_cast<std::size_t>(header.original_message_size) >
        options.max_original_message_size) {
        return make_error(ErrorCode::frame_too_large, 36,
                          "encrypted original message exceeds the limit");
    }

    const std::uint64_t expected_size =
        static_cast<std::uint64_t>(kTransformHeaderSize) +
        static_cast<std::uint64_t>(header.original_message_size);
    if (expected_size > std::numeric_limits<std::size_t>::max()) {
        return make_error(ErrorCode::size_overflow, 36,
                          "transform header plus payload overflows size_t");
    }
    if (payload.size < static_cast<std::size_t>(expected_size)) {
        return make_error(ErrorCode::truncated, payload.size,
                          "encrypted payload is shorter than OriginalMessageSize");
    }
    if (payload.size != static_cast<std::size_t>(expected_size)) {
        return make_error(ErrorCode::trailing_data,
                          static_cast<std::size_t>(expected_size),
                          "bytes follow the encrypted SMB2 payload");
    }

    TransformFrame frame{};
    frame.header = header;
    frame.encrypted_payload =
        payload.subspan(kTransformHeaderSize,
                        static_cast<std::size_t>(header.original_message_size));
    return frame;
}

Result<CompressionTransformFrame> parse_compression_transform_frame(
    ByteSpan payload,
    const TransformParseOptions& options) {
    if (payload.size < kCompressionTransformHeaderSize) {
        return make_error(
            ErrorCode::truncated, payload.size,
            "SMB2 compression transform header is shorter than 16 bytes");
    }
    if (load_le32(payload.data) != kCompressionTransformProtocolId) {
        return make_error(ErrorCode::invalid_magic, 0,
                          "compression protocol magic must be FC 53 4D 42");
    }

    const std::uint32_t original_size = load_le32(payload.data + 4U);
    const std::uint16_t algorithm = load_le16(payload.data + 8U);
    const std::uint16_t flags = load_le16(payload.data + 10U);
    const std::uint32_t offset = load_le32(payload.data + 12U);

    if ((flags & ~kCompressionFlagChained) != 0U) {
        return make_error(ErrorCode::invalid_transform_flags, 10,
                          "unsupported compression transform flags");
    }
    if (algorithm != kCompressionNone && algorithm != kCompressionLznt1 &&
        algorithm != kCompressionLz77 && algorithm != kCompressionLz77Huffman) {
        return make_error(ErrorCode::invalid_context, 8,
                          "unknown compression algorithm");
    }
    if (offset < kCompressionTransformHeaderSize) {
        return make_error(ErrorCode::invalid_offset, 12,
                          "compression data overlaps its transform header");
    }
    const std::uint64_t end =
        static_cast<std::uint64_t>(original_size) +
        static_cast<std::uint64_t>(offset);
    if (end > std::numeric_limits<std::uint32_t>::max()) {
        return make_error(
            ErrorCode::offset_overflow, 4,
            "OriginalMessageSize + Offset wraps the 32-bit SMB field space");
    }
    if (end > std::numeric_limits<std::size_t>::max()) {
        return make_error(ErrorCode::size_overflow, 4,
                          "OriginalMessageSize + Offset overflows size_t");
    }
    if (end > options.max_original_message_size) {
        return make_error(ErrorCode::frame_too_large, 4,
                          "compressed segment exceeds the configured limit");
    }
    if (static_cast<std::size_t>(end) > payload.size) {
        return make_error(ErrorCode::invalid_offset,
                          static_cast<std::size_t>(end),
                          "compressed segment ends outside the frame");
    }
    if (static_cast<std::size_t>(end) != payload.size) {
        return make_error(ErrorCode::trailing_data,
                          static_cast<std::size_t>(end),
                          "bytes follow the compressed segment");
    }

    CompressionTransformFrame frame{};
    frame.original_message_size = original_size;
    frame.algorithm = algorithm;
    frame.flags = flags;
    frame.offset = offset;
    frame.compressed_data =
        payload.subspan(static_cast<std::size_t>(offset),
                        static_cast<std::size_t>(original_size));
    return frame;
}

std::size_t NonceRegistry::NonceHash::operator()(const Nonce& nonce) const
    noexcept {
    std::uint64_t hash = 1469598103934665603ULL;
    for (const std::uint8_t byte : nonce) {
        hash ^= static_cast<std::uint64_t>(byte);
        hash *= 1099511628211ULL;
    }
    return static_cast<std::size_t>(hash);
}

Validation NonceRegistry::check_and_record(std::uint64_t session_id,
                                           const Nonce& nonce) {
    auto session = nonces_.find(session_id);
    if (session == nonces_.end()) {
        if (max_nonces_per_session_ == 0U) {
            return make_error(ErrorCode::resource_limit, 0,
                              "nonce history limit reached for this session");
        }
        session = nonces_.emplace(session_id, std::unordered_set<Nonce, NonceHash>{})
                      .first;
    }
    auto& session_nonces = session->second;
    if (session_nonces.find(nonce) != session_nonces.end()) {
        return make_error(ErrorCode::nonce_reuse, 0,
                          "nonce was already used for this session");
    }
    if (session_nonces.size() >= max_nonces_per_session_) {
        return make_error(ErrorCode::resource_limit, 0,
                          "nonce history limit reached for this session");
    }
    session_nonces.insert(nonce);
    return success();
}

bool NonceRegistry::contains(std::uint64_t session_id,
                             const Nonce& nonce) const {
    const auto session = nonces_.find(session_id);
    if (session == nonces_.end()) {
        return false;
    }
    return session->second.find(nonce) != session->second.end();
}

std::size_t NonceRegistry::count(std::uint64_t session_id) const {
    const auto session = nonces_.find(session_id);
    if (session == nonces_.end()) {
        return 0U;
    }
    return session->second.size();
}

void NonceRegistry::clear_session(std::uint64_t session_id) {
    nonces_.erase(session_id);
}

void NonceRegistry::clear() {
    nonces_.clear();
}

}  // namespace smb311
