#include "smb311/negotiate.hpp"

#include <limits>
#include <string>
#include <unordered_set>

namespace smb311 {
namespace {

constexpr std::size_t kNegotiateRequestFixedSize = 36U;
constexpr std::size_t kNegotiateResponseFixedSize = 65U;
constexpr std::size_t kNegotiateContextHeaderSize = 8U;
constexpr std::size_t kRequestDialectsOffset =
    kSmb2HeaderSize + kNegotiateRequestFixedSize;
constexpr std::size_t kResponseContextsBase =
    kSmb2HeaderSize + kNegotiateResponseFixedSize;

bool checked_add(std::size_t left, std::size_t right,
                 std::size_t& output) noexcept {
    if (right > std::numeric_limits<std::size_t>::max() - left) {
        return false;
    }
    output = left + right;
    return true;
}

Result<std::size_t> align8(std::size_t value) {
    if (value > std::numeric_limits<std::size_t>::max() - 7U) {
        return make_error(ErrorCode::size_overflow, value,
                          "8-byte alignment overflows size_t");
    }
    return (value + 7U) & ~static_cast<std::size_t>(7U);
}

Result<std::vector<NegotiateContext>> parse_context_list(
    ByteSpan message,
    std::uint32_t context_offset,
    std::uint16_t context_count) {
    std::vector<NegotiateContext> contexts;
    if (context_count == 0U) {
        if (context_offset != 0U) {
            return make_error(ErrorCode::invalid_offset, 0,
                              "context offset must be zero when count is zero");
        }
        return contexts;
    }
    if ((context_offset & 7U) != 0U) {
        return make_error(ErrorCode::invalid_alignment, 0,
                          "negotiate context offset must be 8-byte aligned");
    }
    if (context_offset > message.size) {
        return make_error(ErrorCode::invalid_offset, 0,
                          "negotiate context offset lies outside the message");
    }

    contexts.reserve(context_count);
    std::size_t cursor = static_cast<std::size_t>(context_offset);
    for (std::uint16_t index = 0; index < context_count; ++index) {
        if (cursor > message.size ||
            message.size - cursor < kNegotiateContextHeaderSize) {
            return make_error(ErrorCode::truncated, cursor,
                              "negotiate context header is truncated");
        }

        const std::uint16_t type = load_le16(message.data + cursor);
        const std::uint16_t data_length = load_le16(message.data + cursor + 2U);
        const std::uint32_t reserved = load_le32(message.data + cursor + 4U);
        if (reserved != 0U) {
            return make_error(ErrorCode::invalid_reserved_field, cursor + 4U,
                              "negotiate context Reserved must be zero");
        }

        std::size_t data_start = 0;
        if (!checked_add(cursor, kNegotiateContextHeaderSize, data_start) ||
            data_start > message.size ||
            static_cast<std::size_t>(data_length) > message.size - data_start) {
            return make_error(ErrorCode::truncated, cursor,
                              "negotiate context data is truncated");
        }

        NegotiateContext context{};
        context.type = type;
        context.data =
            message.subspan(data_start, static_cast<std::size_t>(data_length));

        if (type == kNegotiateContextPreauthIntegrity) {
            auto parsed = parse_preauth_integrity_capabilities(context.data);
            if (!parsed) {
                return parsed.error();
            }
        } else if (type == kNegotiateContextEncryption) {
            auto parsed = parse_encryption_capabilities(context.data);
            if (!parsed) {
                return parsed.error();
            }
        } else if (type == kNegotiateContextCompression) {
            auto parsed = parse_compression_capabilities(context.data);
            if (!parsed) {
                return parsed.error();
            }
        } else if (type == kNegotiateContextSigning) {
            auto parsed = parse_signing_capabilities(context.data);
            if (!parsed) {
                return parsed.error();
            }
        }
        contexts.push_back(context);

        std::size_t data_end = 0;
        if (!checked_add(data_start, static_cast<std::size_t>(data_length),
                         data_end)) {
            return make_error(ErrorCode::size_overflow, data_start,
                              "negotiate context end overflows size_t");
        }
        if (index + 1U < context_count) {
            auto aligned = align8(data_end);
            if (!aligned) {
                return aligned.error();
            }
            cursor = aligned.value();
        } else {
            cursor = data_end;
        }
        if (cursor > message.size) {
            return make_error(ErrorCode::truncated, data_end,
                              "negotiate context padding exceeds the message");
        }
    }
    return contexts;
}

template <typename T>
bool contains(const std::vector<T>& values, T value) {
    for (const T candidate : values) {
        if (candidate == value) {
            return true;
        }
    }
    return false;
}

Validation validate_context_uniqueness(
    const std::vector<NegotiateContext>& contexts,
    const NegotiatePolicy& policy) {
    std::unordered_set<std::uint16_t> seen;
    for (const NegotiateContext& context : contexts) {
        if (!seen.insert(context.type).second) {
            return make_error(ErrorCode::duplicate_context, 0,
                              "duplicate negotiate context type");
        }
        if (policy.reject_unknown_contexts &&
            context.type != kNegotiateContextPreauthIntegrity &&
            context.type != kNegotiateContextEncryption &&
            context.type != kNegotiateContextCompression &&
            context.type != kNegotiateContextSigning) {
            return make_error(ErrorCode::invalid_context, 0,
                              "unknown negotiate context is not allowed");
        }
    }
    return success();
}

Validation validate_preauth_context(const NegotiateContext& context,
                                    bool response,
                                    const NegotiatePolicy& policy) {
    auto parsed = parse_preauth_integrity_capabilities(context.data);
    if (!parsed) {
        return parsed.error();
    }
    const auto& capabilities = parsed.value();
    if (capabilities.hash_algorithms.empty()) {
        return make_error(ErrorCode::missing_context, 0,
                          "preauth hash algorithm list must not be empty");
    }
    if (response && capabilities.hash_algorithms.size() != 1U) {
        return make_error(ErrorCode::invalid_context, 0,
                          "server must select exactly one preauth hash");
    }
    for (const std::uint16_t algorithm : capabilities.hash_algorithms) {
        if (policy.require_sha512_only && algorithm != kHashSha512) {
            return make_error(ErrorCode::unsupported_hash_algorithm, 0,
                              "only SHA-512 preauth is allowed");
        }
    }
    return success();
}

Validation validate_encryption_context(const NegotiateContext& context,
                                       bool response,
                                       const NegotiatePolicy& policy) {
    auto parsed = parse_encryption_capabilities(context.data);
    if (!parsed) {
        return parsed.error();
    }
    const auto& capabilities = parsed.value();
    if (capabilities.ciphers.empty()) {
        return make_error(ErrorCode::missing_context, 0,
                          "encryption cipher list must not be empty");
    }
    if (response && capabilities.ciphers.size() != 1U) {
        return make_error(ErrorCode::invalid_context, 0,
                          "server must select exactly one encryption cipher");
    }
    std::unordered_set<std::uint16_t> seen;
    for (const std::uint16_t cipher : capabilities.ciphers) {
        const bool known = cipher == kCipherAes128Ccm ||
                           cipher == kCipherAes128Gcm ||
                           cipher == kCipherAes256Ccm ||
                           cipher == kCipherAes256Gcm;
        if (!known) {
            return make_error(ErrorCode::unsupported_cipher, 0,
                              "unknown encryption cipher");
        }
        if (policy.require_gcm_only && cipher != kCipherAes128Gcm &&
            cipher != kCipherAes256Gcm) {
            return make_error(ErrorCode::unsupported_cipher, 0,
                              "only AES-128-GCM and AES-256-GCM are allowed");
        }
        if (!seen.insert(cipher).second) {
            return make_error(ErrorCode::invalid_context, 0,
                              "duplicate encryption cipher");
        }
    }
    return success();
}

Validation validate_optional_contexts(
    const std::vector<NegotiateContext>& contexts) {
    for (const NegotiateContext& context : contexts) {
        if (context.type == kNegotiateContextCompression) {
            auto parsed = parse_compression_capabilities(context.data);
            if (!parsed) {
                return parsed.error();
            }
            for (const std::uint16_t algorithm : parsed.value().algorithms) {
                if (algorithm != kCompressionNone &&
                    algorithm != kCompressionLznt1 &&
                    algorithm != kCompressionLz77 &&
                    algorithm != kCompressionLz77Huffman) {
                    return make_error(ErrorCode::invalid_context, 0,
                                      "unknown compression algorithm");
                }
            }
        } else if (context.type == kNegotiateContextSigning) {
            auto parsed = parse_signing_capabilities(context.data);
            if (!parsed) {
                return parsed.error();
            }
            for (const std::uint16_t algorithm : parsed.value().algorithms) {
                if (algorithm != kSigningHmacSha256 &&
                    algorithm != kSigningAesCmac128 &&
                    algorithm != kSigningAesCmac256) {
                    return make_error(ErrorCode::invalid_context, 0,
                                      "unknown signing algorithm");
                }
            }
        }
    }
    return success();
}

}  // namespace

Result<NegotiateRequest> parse_negotiate_request(ByteSpan smb2_message) {
    auto header_result = parse_smb2_header(smb2_message);
    if (!header_result) {
        return header_result.error();
    }
    const Smb2Header& header = header_result.value();
    if (header.command != kSmb2Negotiate || is_server_response(header)) {
        return make_error(ErrorCode::invalid_state, 0,
                          "message is not a NEGOTIATE request");
    }
    if (header.next_command != 0U) {
        return make_error(ErrorCode::invalid_context, 20,
                          "NEGOTIATE must not be a compound message");
    }
    if (smb2_message.size < kRequestDialectsOffset) {
        return make_error(ErrorCode::truncated, smb2_message.size,
                          "NEGOTIATE request fixed body is truncated");
    }
    if (load_le16(smb2_message.data + 64U) != kNegotiateRequestFixedSize) {
        return make_error(ErrorCode::invalid_structure_size, 64,
                          "NEGOTIATE request StructureSize must be 36");
    }

    const std::uint16_t dialect_count = load_le16(smb2_message.data + 66U);
    if (dialect_count == 0U) {
        return make_error(ErrorCode::invalid_context, 66,
                          "NEGOTIATE request has no dialects");
    }
    if (load_le16(smb2_message.data + 70U) != 0U) {
        return make_error(ErrorCode::invalid_reserved_field, 70,
                          "NEGOTIATE request Reserved must be zero");
    }

    std::size_t dialects_bytes = 0;
    if (!checked_add(static_cast<std::size_t>(dialect_count), 0U,
                     dialects_bytes)) {
        return make_error(ErrorCode::size_overflow, 66,
                          "dialect count overflow");
    }
    if (dialects_bytes > (std::numeric_limits<std::size_t>::max() / 2U)) {
        return make_error(ErrorCode::size_overflow, 66,
                          "dialect array size overflow");
    }
    dialects_bytes *= 2U;
    std::size_t dialects_end = 0;
    if (!checked_add(kRequestDialectsOffset, dialects_bytes, dialects_end) ||
        dialects_end > smb2_message.size) {
        return make_error(ErrorCode::truncated, kRequestDialectsOffset,
                          "NEGOTIATE dialect array is truncated");
    }

    const std::uint32_t context_offset = load_le32(smb2_message.data + 92U);
    const std::uint16_t context_count = load_le16(smb2_message.data + 96U);
    if (load_le16(smb2_message.data + 98U) != 0U) {
        return make_error(ErrorCode::invalid_reserved_field, 98,
                          "NEGOTIATE request Reserved2 must be zero");
    }
    if (context_count != 0U &&
        static_cast<std::size_t>(context_offset) < dialects_end) {
        return make_error(ErrorCode::invalid_offset, 92,
                          "negotiate contexts overlap the dialect array");
    }
    auto contexts_result =
        parse_context_list(smb2_message, context_offset, context_count);
    if (!contexts_result) {
        return contexts_result.error();
    }

    NegotiateRequest request{};
    request.security_mode = load_le16(smb2_message.data + 68U);
    request.capabilities = load_le32(smb2_message.data + 72U);
    for (std::size_t index = 0; index < request.client_guid.size(); ++index) {
        request.client_guid[index] = smb2_message.data[76U + index];
    }
    request.dialects.reserve(dialect_count);
    for (std::uint16_t index = 0; index < dialect_count; ++index) {
        request.dialects.push_back(
            load_le16(smb2_message.data + kRequestDialectsOffset +
                      static_cast<std::size_t>(index) * 2U));
    }
    request.contexts = std::move(contexts_result.value());
    return request;
}

Result<NegotiateResponse> parse_negotiate_response(ByteSpan smb2_message) {
    auto header_result = parse_smb2_header(smb2_message);
    if (!header_result) {
        return header_result.error();
    }
    const Smb2Header& header = header_result.value();
    if (header.command != kSmb2Negotiate || !is_server_response(header)) {
        return make_error(ErrorCode::invalid_state, 0,
                          "message is not a NEGOTIATE response");
    }
    if (header.next_command != 0U) {
        return make_error(ErrorCode::invalid_context, 20,
                          "NEGOTIATE must not be a compound message");
    }
    if (smb2_message.size < kResponseContextsBase) {
        return make_error(ErrorCode::truncated, smb2_message.size,
                          "NEGOTIATE response fixed body is truncated");
    }
    if (load_le16(smb2_message.data + 64U) != kNegotiateResponseFixedSize) {
        return make_error(ErrorCode::invalid_structure_size, 64,
                          "NEGOTIATE response StructureSize must be 65");
    }

    const std::uint16_t context_count = load_le16(smb2_message.data + 70U);
    const std::uint32_t context_offset = load_le32(smb2_message.data + 124U);
    if (context_count != 0U &&
        static_cast<std::size_t>(context_offset) < kResponseContextsBase) {
        return make_error(ErrorCode::invalid_offset, 124,
                          "negotiate contexts overlap the fixed body");
    }
    auto contexts_result =
        parse_context_list(smb2_message, context_offset, context_count);
    if (!contexts_result) {
        return contexts_result.error();
    }

    const std::uint16_t security_offset = load_le16(smb2_message.data + 120U);
    const std::uint16_t security_length = load_le16(smb2_message.data + 122U);
    ByteSpan security_buffer{};
    if (security_length != 0U) {
        if ((security_offset & 7U) != 0U) {
            return make_error(ErrorCode::invalid_alignment, 120,
                              "security buffer offset must be 8-byte aligned");
        }
        if (static_cast<std::size_t>(security_offset) > smb2_message.size ||
            static_cast<std::size_t>(security_length) >
                smb2_message.size -
                    static_cast<std::size_t>(security_offset)) {
            return make_error(ErrorCode::invalid_offset, 120,
                              "security buffer lies outside the message");
        }
        security_buffer =
            smb2_message.subspan(static_cast<std::size_t>(security_offset),
                                 static_cast<std::size_t>(security_length));
    }

    NegotiateResponse response{};
    response.security_mode = load_le16(smb2_message.data + 66U);
    response.dialect_revision = load_le16(smb2_message.data + 68U);
    for (std::size_t index = 0; index < response.server_guid.size(); ++index) {
        response.server_guid[index] = smb2_message.data[72U + index];
    }
    response.capabilities = load_le32(smb2_message.data + 88U);
    response.max_transact_size = load_le32(smb2_message.data + 92U);
    response.max_read_size = load_le32(smb2_message.data + 96U);
    response.max_write_size = load_le32(smb2_message.data + 100U);
    response.system_time = load_le64(smb2_message.data + 104U);
    response.server_start_time = load_le64(smb2_message.data + 112U);
    response.security_buffer = security_buffer;
    response.contexts = std::move(contexts_result.value());
    return response;
}

Result<PreauthIntegrityCapabilities> parse_preauth_integrity_capabilities(
    ByteSpan data) {
    if (data.size < 4U) {
        return make_error(ErrorCode::truncated, 0,
                          "preauth integrity context is truncated");
    }
    const std::uint16_t count = load_le16(data.data);
    const std::uint16_t salt_length = load_le16(data.data + 2U);
    const std::size_t algorithms_bytes =
        static_cast<std::size_t>(count) * 2U;
    std::size_t expected = 0;
    if (!checked_add(4U, algorithms_bytes, expected) ||
        !checked_add(expected, static_cast<std::size_t>(salt_length),
                     expected)) {
        return make_error(ErrorCode::size_overflow, 0,
                          "preauth context size overflows");
    }
    if (expected != data.size) {
        return make_error(ErrorCode::invalid_context, 0,
                          "preauth context DataLength is inconsistent");
    }

    PreauthIntegrityCapabilities capabilities{};
    capabilities.hash_algorithms.reserve(count);
    for (std::uint16_t index = 0; index < count; ++index) {
        capabilities.hash_algorithms.push_back(
            load_le16(data.data + 4U + static_cast<std::size_t>(index) * 2U));
    }
    const std::size_t salt_offset = 4U + algorithms_bytes;
    capabilities.salt.assign(data.data + salt_offset,
                             data.data + salt_offset +
                                 static_cast<std::size_t>(salt_length));
    return capabilities;
}

Result<EncryptionCapabilities> parse_encryption_capabilities(ByteSpan data) {
    if (data.size < 2U) {
        return make_error(ErrorCode::truncated, 0,
                          "encryption capabilities context is truncated");
    }
    const std::uint16_t count = load_le16(data.data);
    if (data.size != 2U + static_cast<std::size_t>(count) * 2U) {
        return make_error(ErrorCode::invalid_context, 0,
                          "encryption context DataLength is inconsistent");
    }
    EncryptionCapabilities capabilities{};
    capabilities.ciphers.reserve(count);
    for (std::uint16_t index = 0; index < count; ++index) {
        capabilities.ciphers.push_back(
            load_le16(data.data + 2U + static_cast<std::size_t>(index) * 2U));
    }
    return capabilities;
}

Result<CompressionCapabilities> parse_compression_capabilities(ByteSpan data) {
    if (data.size < 4U) {
        return make_error(ErrorCode::truncated, 0,
                          "compression capabilities context is truncated");
    }
    const std::uint16_t count = load_le16(data.data);
    const std::uint16_t flags = load_le16(data.data + 2U);
    if (data.size != 4U + static_cast<std::size_t>(count) * 2U) {
        return make_error(ErrorCode::invalid_context, 0,
                          "compression context DataLength is inconsistent");
    }
    CompressionCapabilities capabilities{};
    capabilities.flags = flags;
    capabilities.algorithms.reserve(count);
    for (std::uint16_t index = 0; index < count; ++index) {
        capabilities.algorithms.push_back(
            load_le16(data.data + 4U + static_cast<std::size_t>(index) * 2U));
    }
    return capabilities;
}

Result<SigningCapabilities> parse_signing_capabilities(ByteSpan data) {
    if (data.size < 2U) {
        return make_error(ErrorCode::truncated, 0,
                          "signing capabilities context is truncated");
    }
    const std::uint16_t count = load_le16(data.data);
    if (data.size != 2U + static_cast<std::size_t>(count) * 2U) {
        return make_error(ErrorCode::invalid_context, 0,
                          "signing context DataLength is inconsistent");
    }
    SigningCapabilities capabilities{};
    capabilities.algorithms.reserve(count);
    for (std::uint16_t index = 0; index < count; ++index) {
        capabilities.algorithms.push_back(
            load_le16(data.data + 2U + static_cast<std::size_t>(index) * 2U));
    }
    return capabilities;
}

Validation validate_negotiate_request(const NegotiateRequest& request,
                                      const NegotiatePolicy& policy) {
    if (policy.require_smb311 &&
        !contains(request.dialects, static_cast<std::uint16_t>(kDialectSmb311))) {
        return make_error(ErrorCode::unsupported_dialect, 0,
                          "SMB 3.1.1 must be offered");
    }

    auto uniqueness = validate_context_uniqueness(request.contexts, policy);
    if (!uniqueness) {
        return uniqueness.error();
    }

    const NegotiateContext* preauth =
        find_context(request.contexts, kNegotiateContextPreauthIntegrity);
    const NegotiateContext* encryption =
        find_context(request.contexts, kNegotiateContextEncryption);
    if (policy.require_preauth_context && preauth == nullptr) {
        return make_error(ErrorCode::missing_context, 0,
                          "preauth integrity context is required");
    }
    if (policy.require_encryption_context && encryption == nullptr) {
        return make_error(ErrorCode::missing_context, 0,
                          "encryption capabilities context is required");
    }
    if (preauth != nullptr) {
        auto result = validate_preauth_context(*preauth, false, policy);
        if (!result) {
            return result.error();
        }
    }
    if (encryption != nullptr) {
        auto result = validate_encryption_context(*encryption, false, policy);
        if (!result) {
            return result.error();
        }
    }
    return validate_optional_contexts(request.contexts);
}

Validation validate_negotiate_response(const NegotiateResponse& response,
                                       const NegotiatePolicy& policy) {
    if (policy.require_smb311 && response.dialect_revision != kDialectSmb311) {
        return make_error(ErrorCode::unsupported_dialect, 0,
                          "negotiated dialect must be SMB 3.1.1");
    }

    auto uniqueness = validate_context_uniqueness(response.contexts, policy);
    if (!uniqueness) {
        return uniqueness.error();
    }

    const NegotiateContext* preauth =
        find_context(response.contexts, kNegotiateContextPreauthIntegrity);
    const NegotiateContext* encryption =
        find_context(response.contexts, kNegotiateContextEncryption);
    if (policy.require_preauth_context && preauth == nullptr) {
        return make_error(ErrorCode::missing_context, 0,
                          "preauth integrity context is required");
    }
    if (policy.require_encryption_context && encryption == nullptr) {
        return make_error(ErrorCode::missing_context, 0,
                          "encryption capabilities context is required");
    }
    if (preauth != nullptr) {
        auto result = validate_preauth_context(*preauth, true, policy);
        if (!result) {
            return result.error();
        }
    }
    if (encryption != nullptr) {
        auto result = validate_encryption_context(*encryption, true, policy);
        if (!result) {
            return result.error();
        }
    }
    return validate_optional_contexts(response.contexts);
}

const NegotiateContext* find_context(const std::vector<NegotiateContext>& contexts,
                                     std::uint16_t type) noexcept {
    for (const NegotiateContext& context : contexts) {
        if (context.type == type) {
            return &context;
        }
    }
    return nullptr;
}

}  // namespace smb311
