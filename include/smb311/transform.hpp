#ifndef SMB311_TRANSFORM_HPP
#define SMB311_TRANSFORM_HPP

#include "smb311/bytes.hpp"
#include "smb311/frame.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <unordered_set>

namespace smb311 {

constexpr std::size_t kTransformHeaderSize = 52U;
constexpr std::size_t kCompressionTransformHeaderSize = 16U;
constexpr std::uint16_t kTransformFlagEncrypted = 0x0001U;
constexpr std::uint16_t kCompressionFlagChained = 0x0001U;

using Nonce = std::array<std::uint8_t, 16>;

struct TransformHeader {
    std::array<std::uint8_t, 16> signature;
    Nonce nonce;
    std::uint32_t original_message_size;
    std::uint16_t reserved;
    std::uint16_t flags;
    std::uint64_t session_id;
};

struct TransformFrame {
    TransformHeader header;
    ByteSpan encrypted_payload;
};

struct CompressionTransformFrame {
    std::uint32_t original_message_size;
    std::uint16_t algorithm;
    std::uint16_t flags;
    std::uint32_t offset;
    ByteSpan compressed_data;
};

struct TransformParseOptions {
    std::size_t max_original_message_size = 16U * 1024U * 1024U;
};

enum class WireFrameKind {
    plaintext_smb2,
    encrypted_smb2,
    compressed_smb2,
    unknown
};

WireFrameKind classify_wire_frame(ByteSpan payload) noexcept;

Result<TransformHeader> parse_transform_header(ByteSpan payload);
Result<TransformFrame> parse_transform_frame(
    ByteSpan payload,
    const TransformParseOptions& options = TransformParseOptions{});

Result<CompressionTransformFrame> parse_compression_transform_frame(
    ByteSpan payload,
    const TransformParseOptions& options = TransformParseOptions{});

class NonceRegistry {
public:
    explicit NonceRegistry(std::size_t max_nonces_per_session = 1048576U)
        : max_nonces_per_session_(max_nonces_per_session) {}

    Validation check_and_record(std::uint64_t session_id, const Nonce& nonce);
    bool contains(std::uint64_t session_id, const Nonce& nonce) const;
    std::size_t count(std::uint64_t session_id) const;
    void clear_session(std::uint64_t session_id);
    void clear();

private:
    struct NonceHash {
        std::size_t operator()(const Nonce& nonce) const noexcept;
    };

    std::size_t max_nonces_per_session_;
    std::map<std::uint64_t, std::unordered_set<Nonce, NonceHash>> nonces_;
};

}  // namespace smb311

#endif
