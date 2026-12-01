#include "smb311/smb311.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <iostream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {

using smb311::ByteSpan;
using Bytes = std::vector<std::uint8_t>;

struct TestFailure : std::runtime_error {
    explicit TestFailure(const std::string& message) : std::runtime_error(message) {}
};

void require(bool condition, const char* expression, const char* file, int line) {
    if (!condition) {
        throw TestFailure(std::string(file) + ":" + std::to_string(line) +
                          ": requirement failed: " + expression);
    }
}

#define REQUIRE(expression) require((expression), #expression, __FILE__, __LINE__)

template <typename T>
void require_error(const smb311::Result<T>& result, smb311::ErrorCode expected,
                   const char* file, int line) {
    if (result.ok()) {
        throw TestFailure(std::string(file) + ":" + std::to_string(line) +
                          ": expected an error");
    }
    if (result.error().code != expected) {
        throw TestFailure(std::string(file) + ":" + std::to_string(line) +
                          ": unexpected error code " +
                          std::to_string(static_cast<unsigned>(
                              result.error().code)) +
                          " (" + result.error().detail + ")");
    }
}

#define REQUIRE_ERROR(result, code) \
    require_error((result), (code), __FILE__, __LINE__)

void append_u8(Bytes& output, std::uint8_t value) {
    output.push_back(value);
}

void append_u16(Bytes& output, std::uint16_t value) {
    const std::size_t offset = output.size();
    output.resize(offset + 2U);
    smb311::store_le16(output.data() + offset, value);
}

void append_u32(Bytes& output, std::uint32_t value) {
    const std::size_t offset = output.size();
    output.resize(offset + 4U);
    smb311::store_le32(output.data() + offset, value);
}

void append_u64(Bytes& output, std::uint64_t value) {
    const std::size_t offset = output.size();
    output.resize(offset + 8U);
    smb311::store_le64(output.data() + offset, value);
}

void append_zeros(Bytes& output, std::size_t count) {
    output.insert(output.end(), count, 0U);
}

void append_span(Bytes& output, ByteSpan span) {
    output.insert(output.end(), span.data, span.data + span.size);
}

Bytes smb2_header(std::uint16_t command, std::uint32_t flags,
                  std::uint32_t status, std::uint64_t session_id,
                  std::uint32_t next_command) {
    Bytes header(64U, 0U);
    header[0] = 0xFEU;
    header[1] = 0x53U;
    header[2] = 0x4DU;
    header[3] = 0x42U;
    smb311::store_le16(header.data() + 4U, 64U);
    smb311::store_le16(header.data() + 6U, 1U);
    smb311::store_le32(header.data() + 8U, status);
    smb311::store_le16(header.data() + 12U, command);
    smb311::store_le16(header.data() + 14U, 1U);
    smb311::store_le32(header.data() + 16U, flags);
    smb311::store_le32(header.data() + 20U, next_command);
    smb311::store_le64(header.data() + 24U, 1U);
    smb311::store_le64(header.data() + 40U, session_id);
    return header;
}

Bytes with_body(Bytes header, ByteSpan body) {
    append_span(header, body);
    return header;
}

Bytes wrap_netbios(ByteSpan payload) {
    if (payload.size > 0xFFFFFFU) {
        throw TestFailure("test frame exceeds NetBIOS length field");
    }
    Bytes output;
    output.reserve(4U + payload.size);
    output.resize(4U);
    output[0] = 0U;
    smb311::store_be24(output.data() + 1U,
                       static_cast<std::uint32_t>(payload.size));
    append_span(output, payload);
    return output;
}

Bytes make_context(std::uint16_t type, ByteSpan data) {
    REQUIRE(data.size <= 0xFFFFU);
    Bytes context;
    append_u16(context, type);
    append_u16(context, static_cast<std::uint16_t>(data.size));
    append_u32(context, 0U);
    append_span(context, data);
    while ((context.size() & 7U) != 0U) {
        context.push_back(0U);
    }
    return context;
}

Bytes preauth_data(std::uint16_t algorithm, std::size_t salt_length) {
    Bytes data;
    append_u16(data, 1U);
    append_u16(data, static_cast<std::uint16_t>(salt_length));
    append_u16(data, algorithm);
    for (std::size_t index = 0; index < salt_length; ++index) {
        append_u8(data, static_cast<std::uint8_t>(index));
    }
    return data;
}

Bytes encryption_data(std::vector<std::uint16_t> ciphers) {
    Bytes data;
    append_u16(data, static_cast<std::uint16_t>(ciphers.size()));
    for (const std::uint16_t cipher : ciphers) {
        append_u16(data, cipher);
    }
    return data;
}

Bytes compression_data(std::vector<std::uint16_t> algorithms,
                       std::uint16_t flags) {
    Bytes data;
    append_u16(data, static_cast<std::uint16_t>(algorithms.size()));
    append_u16(data, flags);
    for (const std::uint16_t algorithm : algorithms) {
        append_u16(data, algorithm);
    }
    return data;
}

Bytes signing_data(std::vector<std::uint16_t> algorithms) {
    Bytes data;
    append_u16(data, static_cast<std::uint16_t>(algorithms.size()));
    for (const std::uint16_t algorithm : algorithms) {
        append_u16(data, algorithm);
    }
    return data;
}

Bytes negotiate_request(std::vector<std::uint16_t> dialects,
                        std::vector<Bytes> contexts) {
    const Bytes preauth = preauth_data(smb311::kHashSha512, 32U);
    const Bytes encryption = encryption_data(
        {smb311::kCipherAes128Gcm, smb311::kCipherAes256Gcm});
    if (contexts.empty()) {
        contexts.push_back(make_context(smb311::kNegotiateContextPreauthIntegrity,
                                        ByteSpan(preauth)));
        contexts.push_back(make_context(smb311::kNegotiateContextEncryption,
                                        ByteSpan(encryption)));
    }

    Bytes body;
    append_u16(body, 36U);
    append_u16(body, static_cast<std::uint16_t>(dialects.size()));
    append_u16(body, 1U);
    append_u16(body, 0U);
    append_u32(body, 0U);
    append_zeros(body, 16U);

    const std::size_t dialect_bytes = dialects.size() * 2U;
    std::size_t context_offset = 64U + 36U + dialect_bytes;
    if ((context_offset & 7U) != 0U) {
        context_offset = (context_offset + 7U) & ~static_cast<std::size_t>(7U);
    }
    append_u32(body, static_cast<std::uint32_t>(context_offset));
    append_u16(body, static_cast<std::uint16_t>(contexts.size()));
    append_u16(body, 0U);
    for (const std::uint16_t dialect : dialects) {
        append_u16(body, dialect);
    }
    while ((64U + body.size()) < context_offset) {
        body.push_back(0U);
    }
    for (const Bytes& context : contexts) {
        append_span(body, ByteSpan(context));
    }

    Bytes message =
        smb2_header(smb311::kSmb2Negotiate, 0U, 0U, 0U, 0U);
    append_span(message, ByteSpan(body));
    return message;
}

Bytes negotiate_response(std::uint16_t dialect,
                         std::vector<Bytes> contexts,
                         std::uint16_t security_mode = 1U) {
    Bytes body;
    append_u16(body, 65U);
    append_u16(body, security_mode);
    append_u16(body, dialect);
    append_u16(body, static_cast<std::uint16_t>(contexts.size()));
    append_zeros(body, 16U);
    append_u32(body, 0U);
    append_u32(body, 1048576U);
    append_u32(body, 1048576U);
    append_u32(body, 1048576U);
    append_u64(body, 0U);
    append_u64(body, 0U);
    append_u16(body, 0U);
    append_u16(body, 0U);
    append_u32(body, 0U);
    append_u8(body, 0U);

    if (!contexts.empty()) {
        while (((64U + body.size()) & 7U) != 0U) {
            body.push_back(0U);
        }
        smb311::store_le32(body.data() + 60U,
                           static_cast<std::uint32_t>(64U + body.size()));
        for (const Bytes& context : contexts) {
            append_span(body, ByteSpan(context));
        }
    }

    Bytes message = smb2_header(smb311::kSmb2Negotiate,
                                smb311::kSmb2FlagServerToRedir, 0U, 0U, 0U);
    append_span(message, ByteSpan(body));
    return message;
}

Bytes session_setup_request() {
    Bytes body(24U, 0U);
    smb311::store_le16(body.data(), 25U);
    return with_body(
        smb2_header(smb311::kSmb2SessionSetup, 0U, 0U, 0U, 0U),
        ByteSpan(body));
}

Bytes session_setup_response(std::uint32_t status, std::uint64_t session_id) {
    Bytes body(8U, 0U);
    smb311::store_le16(body.data(), 9U);
    return with_body(smb2_header(smb311::kSmb2SessionSetup,
                                 smb311::kSmb2FlagServerToRedir, status,
                                 session_id, 0U),
                     ByteSpan(body));
}

Bytes plain_smb2(std::uint16_t command, std::uint64_t session_id) {
    Bytes body(8U, 0U);
    return with_body(
        smb2_header(command, 0U, 0U, session_id, 0U),
        ByteSpan(body));
}

Bytes make_transform_frame(std::uint64_t session_id,
                           const smb311::Nonce& nonce,
                           ByteSpan plaintext,
                           std::uint16_t flags = smb311::kTransformFlagEncrypted) {
    Bytes frame;
    frame.resize(52U);
    frame[0] = 0xFDU;
    frame[1] = 0x53U;
    frame[2] = 0x4DU;
    frame[3] = 0x42U;
    for (std::size_t index = 0; index < 16U; ++index) {
        frame[4U + index] = 0xA5U;
    }
    for (std::size_t index = 0; index < nonce.size(); ++index) {
        frame[20U + index] = nonce[index];
    }
    smb311::store_le32(frame.data() + 36U,
                       static_cast<std::uint32_t>(plaintext.size));
    smb311::store_le16(frame.data() + 40U, 0U);
    smb311::store_le16(frame.data() + 42U, flags);
    smb311::store_le64(frame.data() + 44U, session_id);
    append_span(frame, plaintext);
    return frame;
}

Bytes compression_header(std::uint32_t original_size,
                         std::uint16_t algorithm,
                         std::uint16_t flags,
                         std::uint32_t offset,
                         std::size_t payload_size) {
    Bytes frame(payload_size, 0U);
    REQUIRE(payload_size >= 16U);
    frame[0] = 0xFCU;
    frame[1] = 0x53U;
    frame[2] = 0x4DU;
    frame[3] = 0x42U;
    smb311::store_le32(frame.data() + 4U, original_size);
    smb311::store_le16(frame.data() + 8U, algorithm);
    smb311::store_le16(frame.data() + 10U, flags);
    smb311::store_le32(frame.data() + 12U, offset);
    return frame;
}

smb311::Nonce nonce(std::uint8_t tag) {
    smb311::Nonce value{};
    for (std::size_t index = 0; index < value.size(); ++index) {
        value[index] = static_cast<std::uint8_t>(tag + index);
    }
    return value;
}

void test_sha512_vectors() {
    const std::string empty;
    const auto empty_digest = smb311::Sha512::hash(ByteSpan(empty));
    REQUIRE(smb311::to_hex(ByteSpan(empty_digest.data(), empty_digest.size())) ==
            "cf83e1357eefb8bdf1542850d66d8007d620e4050b5715dc83f4a921d36ce9ce"
            "47d0d13c5d85f2b0ff8318d2877eec2f63b931bd47417a81a538327af927da3e");

    const std::string abc = "abc";
    const auto abc_digest = smb311::Sha512::hash(ByteSpan(abc));
    REQUIRE(smb311::to_hex(ByteSpan(abc_digest.data(), abc_digest.size())) ==
            "ddaf35a193617abacc417349ae20413112e6fa4e89a97ea20a9eeee64b55d39a"
            "2192992a274fc1a836ba3c23a3feebbd454d4423643ce80e2a9ac94fa54ca49f");

    smb311::Sha512 incremental;
    const std::string a = "a";
    const std::string bc = "bc";
    incremental.update(ByteSpan(a));
    incremental.update(ByteSpan(bc));
    const auto split_digest = incremental.finalize();
    REQUIRE(split_digest == abc_digest);

    const std::string million_a(1000000U, 'a');
    const auto million_digest = smb311::Sha512::hash(ByteSpan(million_a));
    REQUIRE(smb311::to_hex(ByteSpan(million_digest.data(), million_digest.size())) ==
            "e718483d0ce769644e2e42c7bc15b4638e1f98b13b2044285632a803afa973eb"
            "de0ff244877ea60a4cb0432ce577c31beb009c5c2c49aa2e4eadb217ad8cc09b");
}

void test_netbios_and_header() {
    const Bytes message = plain_smb2(smb311::kSmb2Create, 0U);
    const Bytes wire = wrap_netbios(ByteSpan(message));
    auto parsed = smb311::parse_session_frame(ByteSpan(wire));
    REQUIRE(parsed.ok());
    REQUIRE(parsed.value().netbios.declared_size == message.size());
    REQUIRE(parsed.value().smb2.messages.size() == 1U);
    REQUIRE(parsed.value().smb2.messages[0].header.command ==
            smb311::kSmb2Create);
    REQUIRE(parsed.value().smb2.messages[0].header.structure_size == 64U);

    Bytes fields = smb2_header(smb311::kSmb2Write,
                               smb311::kSmb2FlagSigned, 0xC0000123U,
                               0x1122334455667788ULL, 0U);
    smb311::store_le16(fields.data() + 6U, 9U);
    smb311::store_le16(fields.data() + 14U, 7U);
    smb311::store_le64(fields.data() + 24U, 0x8877665544332211ULL);
    smb311::store_le32(fields.data() + 36U, 0xAABBCCDDU);
    for (std::size_t index = 0; index < 16U; ++index) {
        fields[48U + index] = static_cast<std::uint8_t>(0x30U + index);
    }
    auto fields_result = smb311::parse_smb2_header(ByteSpan(fields));
    REQUIRE(fields_result.ok());
    REQUIRE(fields_result.value().credit_charge == 9U);
    REQUIRE(fields_result.value().credit_request == 7U);
    REQUIRE(fields_result.value().status == 0xC0000123U);
    REQUIRE(fields_result.value().command == smb311::kSmb2Write);
    REQUIRE(fields_result.value().flags == smb311::kSmb2FlagSigned);
    REQUIRE(fields_result.value().message_id == 0x8877665544332211ULL);
    REQUIRE(fields_result.value().tree_id == 0xAABBCCDDU);
    REQUIRE(fields_result.value().session_id ==
            0x1122334455667788ULL);
    REQUIRE(fields_result.value().signature[0] == 0x30U);
    REQUIRE(fields_result.value().signature[15] == 0x3FU);

    Bytes trailing = wire;
    trailing.push_back(0U);
    auto trailing_result = smb311::parse_netbios_frame(ByteSpan(trailing));
    REQUIRE_ERROR(trailing_result, smb311::ErrorCode::trailing_data);

    Bytes bad_type = wire;
    bad_type[0] = 0x81U;
    auto type_result = smb311::parse_netbios_frame(ByteSpan(bad_type));
    REQUIRE_ERROR(type_result, smb311::ErrorCode::invalid_netbios_type);

    Bytes truncated = wire;
    truncated.pop_back();
    auto truncated_result = smb311::parse_netbios_frame(ByteSpan(truncated));
    REQUIRE_ERROR(truncated_result, smb311::ErrorCode::truncated);

    smb311::FrameParseOptions options{};
    options.max_frame_size = 32U;
    auto large_result = smb311::parse_netbios_frame(ByteSpan(wire), options);
    REQUIRE_ERROR(large_result, smb311::ErrorCode::frame_too_large);

    Bytes bad_magic = message;
    bad_magic[0] = 0x00U;
    auto magic_result = smb311::parse_smb2_header(ByteSpan(bad_magic));
    REQUIRE_ERROR(magic_result, smb311::ErrorCode::invalid_magic);

    Bytes bad_structure = fields;
    smb311::store_le16(bad_structure.data() + 4U, 63U);
    auto structure_result = smb311::parse_smb2_header(ByteSpan(bad_structure));
    REQUIRE_ERROR(structure_result,
                  smb311::ErrorCode::invalid_structure_size);
}

void test_compound_chain() {
    Bytes valid(144U, 0U);
    Bytes first = smb2_header(smb311::kSmb2Create, 0U, 0U, 0U, 72U);
    Bytes second = smb2_header(smb311::kSmb2Close,
                               smb311::kSmb2FlagRelatedOperations, 0U, 0U, 0U);
    std::copy(first.begin(), first.end(), valid.begin());
    std::copy(second.begin(), second.end(), valid.begin() + 72);
    auto parsed = smb311::parse_smb2_frame(ByteSpan(valid));
    REQUIRE(parsed.ok());
    REQUIRE(parsed.value().messages.size() == 2U);
    REQUIRE(parsed.value().messages[0].offset == 0U);
    REQUIRE(parsed.value().messages[0].size == 72U);
    REQUIRE(parsed.value().messages[1].offset == 72U);
    REQUIRE(parsed.value().messages[1].size == 72U);

    Bytes misaligned = valid;
    smb311::store_le32(misaligned.data() + 20U, 73U);
    auto misaligned_result = smb311::parse_smb2_frame(ByteSpan(misaligned));
    REQUIRE_ERROR(misaligned_result,
                  smb311::ErrorCode::misaligned_next_command);

    Bytes out_of_bounds = valid;
    smb311::store_le32(out_of_bounds.data() + 20U, 256U);
    auto out_result = smb311::parse_smb2_frame(ByteSpan(out_of_bounds));
    REQUIRE_ERROR(out_result,
                  smb311::ErrorCode::next_command_out_of_bounds);

    Bytes loop = valid;
    smb311::store_le32(loop.data() + 72U + 20U, 72U);
    auto loop_result = smb311::parse_smb2_frame(ByteSpan(loop));
    REQUIRE_ERROR(loop_result, smb311::ErrorCode::compound_loop);

    Bytes overlap = valid;
    smb311::store_le32(overlap.data() + 20U, 32U);
    auto overlap_result = smb311::parse_smb2_frame(ByteSpan(overlap));
    REQUIRE_ERROR(overlap_result,
                  smb311::ErrorCode::next_command_out_of_bounds);
}

void test_negotiate_contexts() {
    const Bytes preauth = preauth_data(smb311::kHashSha512, 32U);
    const Bytes encryption = encryption_data(
        {smb311::kCipherAes128Gcm, smb311::kCipherAes256Gcm});
    const Bytes compression = compression_data(
        {smb311::kCompressionLznt1, smb311::kCompressionLz77}, 0U);
    const Bytes signing =
        signing_data({smb311::kSigningAesCmac128, smb311::kSigningAesCmac256});
    std::vector<Bytes> contexts;
    contexts.push_back(make_context(smb311::kNegotiateContextPreauthIntegrity,
                                    ByteSpan(preauth)));
    contexts.push_back(make_context(smb311::kNegotiateContextEncryption,
                                    ByteSpan(encryption)));
    contexts.push_back(make_context(smb311::kNegotiateContextCompression,
                                    ByteSpan(compression)));
    contexts.push_back(make_context(smb311::kNegotiateContextSigning,
                                    ByteSpan(signing)));

    const Bytes request_message =
        negotiate_request({smb311::kDialectSmb311}, contexts);
    auto request = smb311::parse_negotiate_request(ByteSpan(request_message));
    REQUIRE(request.ok());
    REQUIRE(request.value().dialects.size() == 1U);
    REQUIRE(request.value().dialects[0] == smb311::kDialectSmb311);
    REQUIRE(request.value().contexts.size() == 4U);
    REQUIRE(smb311::validate_negotiate_request(request.value()).ok());

    auto preauth_caps = smb311::parse_preauth_integrity_capabilities(
        ByteSpan(preauth));
    REQUIRE(preauth_caps.ok());
    REQUIRE(preauth_caps.value().hash_algorithms.size() == 1U);
    REQUIRE(preauth_caps.value().salt.size() == 32U);

    auto compression_caps =
        smb311::parse_compression_capabilities(ByteSpan(compression));
    REQUIRE(compression_caps.ok());
    REQUIRE(compression_caps.value().algorithms.size() == 2U);

    std::vector<Bytes> response_contexts;
    response_contexts.push_back(make_context(
        smb311::kNegotiateContextPreauthIntegrity,
        ByteSpan(preauth)));
    const Bytes server_encryption =
        encryption_data({smb311::kCipherAes256Gcm});
    response_contexts.push_back(make_context(
        smb311::kNegotiateContextEncryption, ByteSpan(server_encryption)));
    response_contexts.push_back(make_context(
        smb311::kNegotiateContextCompression, ByteSpan(compression)));
    response_contexts.push_back(make_context(smb311::kNegotiateContextSigning,
                                             ByteSpan(signing)));
    const Bytes response_message = negotiate_response(
        smb311::kDialectSmb311, response_contexts);
    auto response =
        smb311::parse_negotiate_response(ByteSpan(response_message));
    REQUIRE(response.ok());
    REQUIRE(response.value().dialect_revision == smb311::kDialectSmb311);
    REQUIRE(response.value().contexts.size() == 4U);
    REQUIRE(smb311::validate_negotiate_response(response.value()).ok());

    Bytes misaligned = request_message;
    const std::uint32_t context_offset = smb311::load_le32(
        misaligned.data() + 64U + 28U);
    smb311::store_le32(misaligned.data() + 64U + 28U,
                       context_offset + 1U);
    auto misaligned_result =
        smb311::parse_negotiate_request(ByteSpan(misaligned));
    REQUIRE_ERROR(misaligned_result, smb311::ErrorCode::invalid_alignment);

    Bytes bad_length = request_message;
    const std::size_t first_context =
        static_cast<std::size_t>(smb311::load_le32(
            bad_length.data() + 64U + 28U));
    const std::uint16_t data_length = smb311::load_le16(
        bad_length.data() + first_context + 2U);
    smb311::store_le16(bad_length.data() + first_context + 2U,
                       static_cast<std::uint16_t>(data_length + 1U));
    auto bad_length_result =
        smb311::parse_negotiate_request(ByteSpan(bad_length));
    REQUIRE_ERROR(bad_length_result, smb311::ErrorCode::invalid_context);

    const Bytes ccm_encryption =
        encryption_data({smb311::kCipherAes128Ccm});
    std::vector<Bytes> ccm_contexts;
    ccm_contexts.push_back(make_context(
        smb311::kNegotiateContextPreauthIntegrity, ByteSpan(preauth)));
    ccm_contexts.push_back(make_context(
        smb311::kNegotiateContextEncryption, ByteSpan(ccm_encryption)));
    const Bytes ccm_message =
        negotiate_request({smb311::kDialectSmb311}, ccm_contexts);
    auto ccm_request = smb311::parse_negotiate_request(ByteSpan(ccm_message));
    REQUIRE(ccm_request.ok());
    REQUIRE_ERROR(smb311::validate_negotiate_request(ccm_request.value()),
                  smb311::ErrorCode::unsupported_cipher);

    const Bytes sha1 = preauth_data(0x0002U, 0U);
    std::vector<Bytes> downgrade_contexts;
    downgrade_contexts.push_back(make_context(
        smb311::kNegotiateContextPreauthIntegrity, ByteSpan(sha1)));
    downgrade_contexts.push_back(make_context(
        smb311::kNegotiateContextEncryption, ByteSpan(encryption)));
    const Bytes sha1_message =
        negotiate_request({smb311::kDialectSmb311}, downgrade_contexts);
    auto sha1_request =
        smb311::parse_negotiate_request(ByteSpan(sha1_message));
    REQUIRE(sha1_request.ok());
    REQUIRE_ERROR(smb311::validate_negotiate_request(sha1_request.value()),
                  smb311::ErrorCode::unsupported_hash_algorithm);

    std::vector<Bytes> duplicate_contexts;
    duplicate_contexts.push_back(make_context(
        smb311::kNegotiateContextPreauthIntegrity, ByteSpan(preauth)));
    duplicate_contexts.push_back(make_context(
        smb311::kNegotiateContextPreauthIntegrity, ByteSpan(preauth)));
    duplicate_contexts.push_back(make_context(
        smb311::kNegotiateContextEncryption, ByteSpan(encryption)));
    const Bytes duplicate_message =
        negotiate_request({smb311::kDialectSmb311}, duplicate_contexts);
    auto duplicate_request =
        smb311::parse_negotiate_request(ByteSpan(duplicate_message));
    REQUIRE(duplicate_request.ok());
    REQUIRE_ERROR(smb311::validate_negotiate_request(duplicate_request.value()),
                  smb311::ErrorCode::duplicate_context);

    const Bytes old_dialect_message =
        negotiate_response(smb311::kDialectSmb302, {});
    auto old_dialect =
        smb311::parse_negotiate_response(ByteSpan(old_dialect_message));
    REQUIRE(old_dialect.ok());
    REQUIRE_ERROR(smb311::validate_negotiate_response(old_dialect.value()),
                  smb311::ErrorCode::unsupported_dialect);
}

void test_preauth_handshake_chain() {
    const Bytes request_message = negotiate_request({smb311::kDialectSmb311}, {});
    const Bytes preauth = preauth_data(smb311::kHashSha512, 32U);
    const Bytes encryption =
        encryption_data({smb311::kCipherAes128Gcm});
    std::vector<Bytes> response_contexts;
    response_contexts.push_back(make_context(
        smb311::kNegotiateContextPreauthIntegrity, ByteSpan(preauth)));
    response_contexts.push_back(make_context(
        smb311::kNegotiateContextEncryption, ByteSpan(encryption)));
    const Bytes response_message =
        negotiate_response(smb311::kDialectSmb311, response_contexts);
    const Bytes setup_request = session_setup_request();
    const Bytes more_processing = session_setup_response(
        smb311::kStatusMoreProcessingRequired, 0U);
    const Bytes setup_request_2 = session_setup_request();
    const Bytes final_success =
        session_setup_response(smb311::kStatusSuccess, 42U);

    smb311::Smb311Guard guard;
    auto step = [&guard](const Bytes& message, smb311::Direction direction) {
        const Bytes wire = wrap_netbios(ByteSpan(message));
        auto result = guard.process(ByteSpan(wire), direction);
        if (!result.ok()) {
            throw TestFailure("handshake step failed: " +
                              std::to_string(static_cast<unsigned>(
                                  result.error().code)) +
                              " (" + result.error().detail + ")");
        }
    };
    step(request_message, smb311::Direction::client_to_server);
    step(response_message, smb311::Direction::server_to_client);
    step(setup_request, smb311::Direction::client_to_server);
    step(more_processing, smb311::Direction::server_to_client);
    step(setup_request_2, smb311::Direction::client_to_server);
    step(final_success, smb311::Direction::server_to_client);

    REQUIRE(guard.handshake_state() == smb311::HandshakeState::established);
    REQUIRE(guard.encryption_required(42U));
    REQUIRE(guard.negotiated_cipher().has_value());
    REQUIRE(*guard.negotiated_cipher() == smb311::kCipherAes128Gcm);

    std::vector<ByteSpan> hashed_messages;
    hashed_messages.push_back(ByteSpan(request_message));
    hashed_messages.push_back(ByteSpan(response_message));
    hashed_messages.push_back(ByteSpan(setup_request));
    hashed_messages.push_back(ByteSpan(more_processing));
    hashed_messages.push_back(ByteSpan(setup_request_2));
    const auto expected =
        smb311::PreauthIntegrity::compute(hashed_messages);
    REQUIRE(guard.preauth_digest() == expected);
    REQUIRE(smb311::to_hex(ByteSpan(expected.data(), expected.size())) ==
            "aa24d0e3203e2e1a8580e723bc0ff81773a9333ed1bff5295ce8aa251720754c"
            "becfff60239438227e66458ff607771870ee0cdfe6af6043aa6a39fcc5c7c146");

    std::vector<ByteSpan> with_success = hashed_messages;
    with_success.push_back(ByteSpan(final_success));
    REQUIRE(smb311::PreauthIntegrity::compute(with_success) != expected);

    const Bytes tree_connect = plain_smb2(smb311::kSmb2TreeConnect, 42U);
    const Bytes downgrade_wire = wrap_netbios(ByteSpan(tree_connect));
    auto downgrade = guard.process(ByteSpan(downgrade_wire),
                                   smb311::Direction::client_to_server);
    REQUIRE_ERROR(downgrade, smb311::ErrorCode::plaintext_downgrade);
}

void test_plaintext_downgrade() {
    smb311::Smb311Guard guard;
    REQUIRE(guard.enforce_encryption(77U, smb311::kCipherAes256Gcm).ok());
    REQUIRE(guard.encryption_required(77U));

    const Bytes plaintext = plain_smb2(smb311::kSmb2TreeConnect, 77U);
    const Bytes wire = wrap_netbios(ByteSpan(plaintext));
    auto result =
        guard.process(ByteSpan(wire), smb311::Direction::client_to_server);
    REQUIRE_ERROR(result, smb311::ErrorCode::plaintext_downgrade);

    smb311::Smb311Guard weak;
    weak.enforce_encryption(78U, smb311::kCipherAes128Gcm);
    REQUIRE_ERROR(weak.enforce_encryption(79U, smb311::kCipherAes128Ccm),
                  smb311::ErrorCode::unsupported_cipher);
}

void test_transform_validation_and_nonce() {
    smb311::Smb311Guard guard;
    REQUIRE(guard.enforce_encryption(42U, smb311::kCipherAes128Gcm).ok());
    guard.set_decrypt_callback(
        [](const smb311::TransformCryptoContext& context,
           std::vector<std::uint8_t>& plaintext) {
            if (context.header.flags != smb311::kTransformFlagEncrypted) {
                return smb311::Validation(smb311::make_error(
                    smb311::ErrorCode::invalid_transform_flags, 42, "flags"));
            }
            plaintext.assign(context.ciphertext.begin(),
                             context.ciphertext.end());
            return smb311::success();
        });

    const Bytes inner = plain_smb2(smb311::kSmb2Create, 42U);
    const smb311::Nonce first_nonce = nonce(1U);
    const Bytes frame =
        make_transform_frame(42U, first_nonce, ByteSpan(inner));
    const Bytes wire = wrap_netbios(ByteSpan(frame));
    auto accepted =
        guard.process(ByteSpan(wire), smb311::Direction::client_to_server);
    REQUIRE(accepted.ok());
    REQUIRE(accepted.value().authenticated);
    REQUIRE(accepted.value().plaintext == inner);
    REQUIRE(guard.nonce_count(42U) == 1U);

    auto replay =
        guard.process(ByteSpan(wire), smb311::Direction::client_to_server);
    REQUIRE_ERROR(replay, smb311::ErrorCode::nonce_reuse);

    const smb311::Nonce second_nonce = nonce(20U);
    const Bytes second_frame =
        make_transform_frame(42U, second_nonce, ByteSpan(inner));
    const Bytes second_wire = wrap_netbios(ByteSpan(second_frame));
    auto second =
        guard.process(ByteSpan(second_wire),
                      smb311::Direction::client_to_server);
    REQUIRE(second.ok());

    REQUIRE(guard.enforce_encryption(43U, smb311::kCipherAes128Gcm).ok());
    const Bytes other_session_inner = plain_smb2(smb311::kSmb2Create, 43U);
    const Bytes other_session_frame =
        make_transform_frame(43U, first_nonce, ByteSpan(other_session_inner));
    const Bytes other_session_wire =
        wrap_netbios(ByteSpan(other_session_frame));
    auto other_session =
        guard.process(ByteSpan(other_session_wire),
                      smb311::Direction::client_to_server);
    REQUIRE(other_session.ok());

    Bytes bad_flags = frame;
    smb311::store_le16(bad_flags.data() + 42U, 0U);
    auto flags_result = smb311::parse_transform_frame(ByteSpan(bad_flags));
    REQUIRE_ERROR(flags_result,
                  smb311::ErrorCode::invalid_transform_flags);

    Bytes trailing = frame;
    trailing.push_back(0U);
    auto trailing_result = smb311::parse_transform_frame(ByteSpan(trailing));
    REQUIRE_ERROR(trailing_result, smb311::ErrorCode::trailing_data);

    const Bytes mismatched_inner = plain_smb2(smb311::kSmb2Create, 43U);
    const Bytes mismatched_frame =
        make_transform_frame(42U, nonce(40U), ByteSpan(mismatched_inner));
    const Bytes mismatched_wire =
        wrap_netbios(ByteSpan(mismatched_frame));
    auto mismatch =
        guard.process(ByteSpan(mismatched_wire),
                      smb311::Direction::client_to_server);
    REQUIRE_ERROR(mismatch,
                  smb311::ErrorCode::session_binding_violation);

    smb311::Smb311Guard no_callback;
    no_callback.enforce_encryption(42U, smb311::kCipherAes128Gcm);
    auto missing_callback = no_callback.process(
        ByteSpan(wire), smb311::Direction::client_to_server);
    REQUIRE_ERROR(missing_callback,
                  smb311::ErrorCode::decrypt_callback_missing);

    smb311::GuardPolicy metadata_only_policy{};
    metadata_only_policy.require_decrypt_callback = false;
    smb311::Smb311Guard metadata_only(metadata_only_policy);
    metadata_only.enforce_encryption(42U, smb311::kCipherAes128Gcm);
    auto metadata_only_result = metadata_only.process(
        ByteSpan(wire), smb311::Direction::client_to_server);
    REQUIRE(metadata_only_result.ok());
    REQUIRE(!metadata_only_result.value().authenticated);
    REQUIRE(!metadata_only_result.value().plaintext_inspected);
    REQUIRE(metadata_only.nonce_count(42U) == 1U);
}

void test_compression_overflow() {
    const Bytes overflow = compression_header(
        0xFFFFFFF0U, smb311::kCompressionLznt1, 0U, 0x20U, 16U);
    auto overflow_result =
        smb311::parse_compression_transform_frame(ByteSpan(overflow));
    REQUIRE_ERROR(overflow_result, smb311::ErrorCode::offset_overflow);

    const Bytes out_of_bounds = compression_header(
        64U, smb311::kCompressionLznt1, 0U, 16U, 16U);
    auto bounds_result =
        smb311::parse_compression_transform_frame(ByteSpan(out_of_bounds));
    REQUIRE_ERROR(bounds_result, smb311::ErrorCode::invalid_offset);

    const Bytes valid = compression_header(
        64U, smb311::kCompressionLznt1, 0U, 16U, 80U);
    auto valid_result =
        smb311::parse_compression_transform_frame(ByteSpan(valid));
    REQUIRE(valid_result.ok());
    REQUIRE(valid_result.value().offset == 16U);
    REQUIRE(valid_result.value().compressed_data.size == 64U);

    smb311::Smb311Guard guard;
    const Bytes wire = wrap_netbios(ByteSpan(valid));
    auto plaintext_compression =
        guard.process(ByteSpan(wire), smb311::Direction::client_to_server);
    REQUIRE_ERROR(plaintext_compression,
                  smb311::ErrorCode::plaintext_downgrade);
}

void test_nonce_registry_scope() {
    smb311::NonceRegistry registry(2U);
    const smb311::Nonce value = nonce(100U);
    REQUIRE(registry.check_and_record(1U, value).ok());
    REQUIRE_ERROR(registry.check_and_record(1U, value),
                  smb311::ErrorCode::nonce_reuse);
    REQUIRE(registry.check_and_record(2U, value).ok());
    REQUIRE(registry.count(1U) == 1U);
    REQUIRE(registry.count(2U) == 1U);
    REQUIRE(registry.check_and_record(1U, nonce(120U)).ok());
    REQUIRE_ERROR(registry.check_and_record(1U, nonce(140U)),
                  smb311::ErrorCode::resource_limit);
}

struct TestCase {
    const char* name;
    void (*function)();
};

}  // namespace

int main() {
    const std::array<TestCase, 8> tests = {{
        {"sha512 vectors", test_sha512_vectors},
        {"NetBIOS and SMB2 header", test_netbios_and_header},
        {"compound chain", test_compound_chain},
        {"negotiate contexts", test_negotiate_contexts},
        {"preauth hash chain", test_preauth_handshake_chain},
        {"plaintext downgrade", test_plaintext_downgrade},
        {"transform and nonce", test_transform_validation_and_nonce},
        {"compression overflow", test_compression_overflow},
    }};

    std::size_t failures = 0;
    for (const TestCase& test : tests) {
        try {
            test.function();
            std::cout << "[PASS] " << test.name << '\n';
        } catch (const std::exception& exception) {
            ++failures;
            std::cerr << "[FAIL] " << test.name << ": " << exception.what()
                      << '\n';
        }
    }
    try {
        test_nonce_registry_scope();
        std::cout << "[PASS] nonce registry scope\n";
    } catch (const std::exception& exception) {
        ++failures;
        std::cerr << "[FAIL] nonce registry scope: " << exception.what()
                  << '\n';
    }

    if (failures != 0U) {
        std::cerr << failures << " test(s) failed\n";
        return 1;
    }
    std::cout << "all tests passed\n";
    return 0;
}
