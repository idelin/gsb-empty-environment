#ifndef SMB311_NEGOTIATE_HPP
#define SMB311_NEGOTIATE_HPP

#include "smb311/bytes.hpp"
#include "smb311/frame.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace smb311 {

constexpr std::uint16_t kNegotiateContextPreauthIntegrity = 0x0001U;
constexpr std::uint16_t kNegotiateContextEncryption = 0x0002U;
constexpr std::uint16_t kNegotiateContextCompression = 0x0003U;
constexpr std::uint16_t kNegotiateContextSigning = 0x0008U;

constexpr std::uint16_t kHashSha512 = 0x0001U;

constexpr std::uint16_t kCipherAes128Ccm = 0x0001U;
constexpr std::uint16_t kCipherAes128Gcm = 0x0002U;
constexpr std::uint16_t kCipherAes256Ccm = 0x0003U;
constexpr std::uint16_t kCipherAes256Gcm = 0x0004U;

constexpr std::uint16_t kCompressionNone = 0x0000U;
constexpr std::uint16_t kCompressionLznt1 = 0x0001U;
constexpr std::uint16_t kCompressionLz77 = 0x0002U;
constexpr std::uint16_t kCompressionLz77Huffman = 0x0003U;

constexpr std::uint16_t kSigningHmacSha256 = 0x0000U;
constexpr std::uint16_t kSigningAesCmac128 = 0x0001U;
constexpr std::uint16_t kSigningAesCmac256 = 0x0002U;

struct NegotiateContext {
    std::uint16_t type;
    ByteSpan data;
};

struct PreauthIntegrityCapabilities {
    std::vector<std::uint16_t> hash_algorithms;
    std::vector<std::uint8_t> salt;
};

struct EncryptionCapabilities {
    std::vector<std::uint16_t> ciphers;
};

struct CompressionCapabilities {
    std::uint16_t flags;
    std::vector<std::uint16_t> algorithms;
};

struct SigningCapabilities {
    std::vector<std::uint16_t> algorithms;
};

struct NegotiateRequest {
    std::uint16_t security_mode;
    std::uint32_t capabilities;
    std::array<std::uint8_t, 16> client_guid;
    std::vector<std::uint16_t> dialects;
    std::vector<NegotiateContext> contexts;
};

struct NegotiateResponse {
    std::uint16_t security_mode;
    std::uint16_t dialect_revision;
    std::array<std::uint8_t, 16> server_guid;
    std::uint32_t capabilities;
    std::uint32_t max_transact_size;
    std::uint32_t max_read_size;
    std::uint32_t max_write_size;
    std::uint64_t system_time;
    std::uint64_t server_start_time;
    ByteSpan security_buffer;
    std::vector<NegotiateContext> contexts;
};

struct NegotiatePolicy {
    bool require_smb311 = true;
    bool require_sha512_only = true;
    bool require_gcm_only = true;
    bool require_preauth_context = true;
    bool require_encryption_context = true;
    bool reject_unknown_contexts = true;
};

Result<NegotiateRequest> parse_negotiate_request(ByteSpan smb2_message);
Result<NegotiateResponse> parse_negotiate_response(ByteSpan smb2_message);

Result<PreauthIntegrityCapabilities> parse_preauth_integrity_capabilities(
    ByteSpan data);
Result<EncryptionCapabilities> parse_encryption_capabilities(ByteSpan data);
Result<CompressionCapabilities> parse_compression_capabilities(ByteSpan data);
Result<SigningCapabilities> parse_signing_capabilities(ByteSpan data);

Validation validate_negotiate_request(
    const NegotiateRequest& request,
    const NegotiatePolicy& policy = NegotiatePolicy{});
Validation validate_negotiate_response(
    const NegotiateResponse& response,
    const NegotiatePolicy& policy = NegotiatePolicy{});

const NegotiateContext* find_context(const std::vector<NegotiateContext>& contexts,
                                     std::uint16_t type) noexcept;

}  // namespace smb311

#endif
