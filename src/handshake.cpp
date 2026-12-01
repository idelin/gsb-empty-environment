#include "tls13_guard/tls13_guard.hpp"

#include "codec.hpp"

#include <algorithm>
#include <array>
#include <string>

namespace tls13_guard {
namespace {

Status malformed_client_hello(std::string message) {
    return Status::failure(ErrorCode::MalformedClientHello, std::move(message));
}

Status malformed_server_hello(std::string message) {
    return Status::failure(ErrorCode::MalformedServerHello, std::move(message));
}

Status malformed_psk(std::string message) {
    return Status::failure(ErrorCode::MalformedPskExtension, std::move(message));
}

Status parse_psk_extension(const Bytes& data, ClientHelloInfo& info) {
    detail::Cursor outer{ByteSpan(data)};

    std::uint16_t identities_length = 0;
    if (!outer.read_u16(identities_length)) {
        return malformed_psk("missing PSK identities length");
    }
    ByteSpan identities_span;
    if (!outer.read_bytes(identities_length, identities_span)) {
        return malformed_psk("PSK identities length exceeds extension data");
    }

    detail::Cursor identities_cursor(identities_span);
    while (!identities_cursor.exhausted()) {
        std::uint16_t ticket_length = 0;
        if (!identities_cursor.read_u16(ticket_length)) {
            return malformed_psk("missing ticket length");
        }
        ByteSpan ticket;
        if (!identities_cursor.read_bytes(ticket_length, ticket) || ticket_length == 0U) {
            return malformed_psk("invalid PSK ticket identity");
        }
        std::uint32_t obfuscated_age = 0;
        if (!identities_cursor.read_u32(obfuscated_age)) {
            return malformed_psk("missing obfuscated ticket age");
        }
        info.psk_identities.push_back(
            PskIdentity{Bytes(ticket.data, ticket.data + ticket.size), obfuscated_age});
    }

    std::uint16_t binders_length = 0;
    if (!outer.read_u16(binders_length)) {
        return malformed_psk("missing PSK binders length");
    }
    ByteSpan binders_span;
    if (!outer.read_bytes(binders_length, binders_span)) {
        return malformed_psk("PSK binders length exceeds extension data");
    }

    detail::Cursor binders_cursor(binders_span);
    while (!binders_cursor.exhausted()) {
        Byte binder_length = 0;
        if (!binders_cursor.read_u8(binder_length)) {
            return malformed_psk("missing binder length");
        }
        ByteSpan binder;
        if (!binders_cursor.read_bytes(binder_length, binder) || binder_length == 0U) {
            return malformed_psk("invalid PSK binder");
        }
        info.psk_binders.push_back(PskBinder{Bytes(binder.data, binder.data + binder.size)});
    }

    if (!outer.exhausted()) {
        return malformed_psk("trailing bytes in PSK extension");
    }
    if (info.psk_identities.empty() || info.psk_binders.empty() ||
        info.psk_identities.size() != info.psk_binders.size()) {
        return malformed_psk("PSK identities and binders must be non-empty and paired");
    }
    return Status::success();
}

Status parse_client_extension_semantics(const Extension& extension,
                                       std::size_t extension_index,
                                       ClientHelloInfo& info) {
    constexpr std::uint16_t kSupportedVersions = 43;
    constexpr std::uint16_t kEarlyData = 42;
    constexpr std::uint16_t kPreSharedKey = 41;
    constexpr std::uint16_t kPskKeyExchangeModes = 45;

    if (extension.type == kSupportedVersions) {
        info.supported_versions_present = true;
        detail::Cursor cursor{ByteSpan(extension.data)};
        Byte list_length = 0;
        if (!cursor.read_u8(list_length)) {
            return malformed_client_hello("supported_versions missing list length");
        }
        ByteSpan versions;
        if (!cursor.read_bytes(list_length, versions) || !cursor.exhausted()) {
            return malformed_client_hello("supported_versions list is truncated");
        }
        if (list_length < 2U || (list_length % 2U) != 0U) {
            return malformed_client_hello("supported_versions list has invalid length");
        }
        detail::Cursor version_cursor(versions);
        while (!version_cursor.exhausted()) {
            std::uint16_t version = 0;
            if (!version_cursor.read_u16(version)) {
                return malformed_client_hello("supported_versions entry is truncated");
            }
            info.supported_versions.push_back(version);
        }
    } else if (extension.type == kEarlyData) {
        if (!extension.data.empty()) {
            return malformed_client_hello("ClientHello early_data extension must be empty");
        }
        info.early_data_present = true;
    } else if (extension.type == kPskKeyExchangeModes) {
        info.psk_modes_present = true;
        detail::Cursor cursor{ByteSpan(extension.data)};
        Byte modes_length = 0;
        if (!cursor.read_u8(modes_length)) {
            return malformed_client_hello("psk_key_exchange_modes missing modes length");
        }
        ByteSpan modes;
        if (!cursor.read_bytes(modes_length, modes) || !cursor.exhausted() || modes_length == 0U) {
            return malformed_client_hello("psk_key_exchange_modes list is invalid");
        }
        for (Byte mode : modes) {
            if (mode > 1U) {
                return malformed_client_hello("unknown PSK key exchange mode");
            }
            info.psk_key_exchange_modes.push_back(mode);
        }
    } else if (extension.type == kPreSharedKey) {
        info.psk_present = true;
        info.psk_extension_index_valid = true;
        info.psk_extension_index = extension_index;
        const Status psk_status = parse_psk_extension(extension.data, info);
        if (!psk_status.ok()) {
            return psk_status;
        }
    }

    return Status::success();
}

}  // namespace

Status parse_extensions(ByteSpan extensions_data, std::vector<Extension>& extensions) {
    extensions.clear();
    detail::Cursor cursor(extensions_data);

    while (cursor.remaining() > 0U) {
        std::uint16_t type = 0;
        std::uint16_t length = 0;
        if (!cursor.read_u16(type) || !cursor.read_u16(length)) {
            return Status::failure(ErrorCode::MalformedExtensions,
                                   "truncated extension header");
        }

        ByteSpan data;
        if (!cursor.read_bytes(length, data)) {
            return Status::failure(ErrorCode::ExtensionLengthOutOfBounds,
                                   "extension type " + std::to_string(type) +
                                       " declares length beyond extensions");
        }

        for (const Extension& existing : extensions) {
            if (existing.type == type) {
                return Status::failure(ErrorCode::DuplicateExtension,
                                       "duplicate extension type " + std::to_string(type));
            }
        }

        extensions.push_back(Extension{type, Bytes(data.data, data.data + data.size)});
    }

    return Status::success();
}

Status parse_client_hello_body(ByteSpan body, ClientHelloInfo& info) {
    info = ClientHelloInfo{};
    detail::Cursor cursor(body);

    if (!cursor.read_u16(info.legacy_version)) {
        return malformed_client_hello("missing legacy_version");
    }

    ByteSpan random_span;
    if (!cursor.read_bytes(32U, random_span)) {
        return malformed_client_hello("missing 32-byte random");
    }
    info.random.assign(random_span.begin(), random_span.end());

    Byte session_id_length = 0;
    if (!cursor.read_u8(session_id_length) || session_id_length > 32U) {
        return malformed_client_hello("invalid legacy session id length");
    }
    if (!cursor.read_vector(session_id_length, info.session_id)) {
        return malformed_client_hello("truncated legacy session id");
    }

    std::uint16_t cipher_suites_length = 0;
    if (!cursor.read_u16(cipher_suites_length) || cipher_suites_length < 2U ||
        (cipher_suites_length % 2U) != 0U) {
        return malformed_client_hello("invalid cipher suites length");
    }
    ByteSpan cipher_suites_span;
    if (!cursor.read_bytes(cipher_suites_length, cipher_suites_span)) {
        return malformed_client_hello("truncated cipher suites");
    }
    detail::Cursor cipher_cursor(cipher_suites_span);
    while (!cipher_cursor.exhausted()) {
        std::uint16_t cipher_suite = 0;
        if (!cipher_cursor.read_u16(cipher_suite)) {
            return malformed_client_hello("truncated cipher suite");
        }
        info.cipher_suites.push_back(cipher_suite);
    }

    Byte compression_methods_length = 0;
    if (!cursor.read_u8(compression_methods_length) || compression_methods_length == 0U) {
        return malformed_client_hello("missing compression methods");
    }
    if (!cursor.read_vector(compression_methods_length, info.compression_methods)) {
        return malformed_client_hello("truncated compression methods");
    }

    std::uint16_t extensions_length = 0;
    if (!cursor.read_u16(extensions_length)) {
        return malformed_client_hello("missing extensions length");
    }
    ByteSpan extensions_span;
    if (!cursor.read_bytes(extensions_length, extensions_span) || !cursor.exhausted()) {
        return malformed_client_hello("extensions length or trailing ClientHello bytes invalid");
    }

    const Status extensions_status = parse_extensions(extensions_span, info.extensions);
    if (!extensions_status.ok()) {
        return extensions_status;
    }

    for (std::size_t extension_index = 0; extension_index < info.extensions.size();
         ++extension_index) {
        const Extension& extension = info.extensions[extension_index];
        const Status semantic_status =
            parse_client_extension_semantics(extension, extension_index, info);
        if (!semantic_status.ok()) {
            return semantic_status;
        }
    }

    return Status::success();
}

Status parse_client_hello(const HandshakeMessage& message, ClientHelloInfo& info) {
    if (message.type != static_cast<Byte>(HandshakeType::ClientHello)) {
        return Status::failure(ErrorCode::MalformedClientHello,
                               "handshake message is not ClientHello");
    }
    return parse_client_hello_body(ByteSpan(message.body), info);
}

Status parse_server_hello_body(ByteSpan body, ServerHelloInfo& info) {
    info = ServerHelloInfo{};
    detail::Cursor cursor(body);

    if (!cursor.read_u16(info.legacy_version)) {
        return malformed_server_hello("missing legacy_version");
    }

    ByteSpan random_span;
    if (!cursor.read_bytes(32U, random_span)) {
        return malformed_server_hello("missing 32-byte random");
    }
    info.random.assign(random_span.begin(), random_span.end());

    Byte session_id_length = 0;
    if (!cursor.read_u8(session_id_length) || session_id_length > 32U) {
        return malformed_server_hello("invalid legacy session id length");
    }
    if (!cursor.read_vector(session_id_length, info.session_id)) {
        return malformed_server_hello("truncated legacy session id");
    }

    if (!cursor.read_u16(info.cipher_suite)) {
        return malformed_server_hello("missing cipher suite");
    }
    if (!cursor.read_u8(info.compression_method) || info.compression_method != 0U) {
        return malformed_server_hello("compression method must be null");
    }

    std::uint16_t extensions_length = 0;
    if (!cursor.read_u16(extensions_length)) {
        return malformed_server_hello("missing extensions length");
    }
    ByteSpan extensions_span;
    if (!cursor.read_bytes(extensions_length, extensions_span) || !cursor.exhausted()) {
        return malformed_server_hello("extensions length or trailing ServerHello bytes invalid");
    }

    const Status extensions_status = parse_extensions(extensions_span, info.extensions);
    if (!extensions_status.ok()) {
        return extensions_status;
    }

    constexpr std::uint16_t kSupportedVersions = 43;
    for (const Extension& extension : info.extensions) {
        if (extension.type != kSupportedVersions) {
            continue;
        }
        info.supported_versions_present = true;
        detail::Cursor version_cursor{ByteSpan(extension.data)};
        if (!version_cursor.read_u16(info.selected_version) || !version_cursor.exhausted()) {
            return malformed_server_hello("ServerHello supported_versions must contain one version");
        }
    }

    info.downgrade_sentinel = is_downgrade_sentinel(info.random);
    info.hello_retry_request = is_hello_retry_request_random(info.random);
    return Status::success();
}

Status parse_server_hello(const HandshakeMessage& message, ServerHelloInfo& info) {
    if (message.type != static_cast<Byte>(HandshakeType::ServerHello)) {
        return Status::failure(ErrorCode::MalformedServerHello,
                               "handshake message is not ServerHello");
    }
    return parse_server_hello_body(ByteSpan(message.body), info);
}

bool is_downgrade_sentinel(const Bytes& random) {
    static constexpr std::array<Byte, 7> kDowngradePrefix = {
        0x44U, 0x4FU, 0x57U, 0x4EU, 0x47U, 0x52U, 0x44U};

    if (random.size() != 32U) {
        return false;
    }
    for (std::size_t index = 0; index < kDowngradePrefix.size(); ++index) {
        if (random[24U + index] != kDowngradePrefix[index]) {
            return false;
        }
    }
    const Byte marker = random[31];
    return marker == 0x00U || marker == 0x01U;
}

bool is_hello_retry_request_random(const Bytes& random) {
    static const Bytes kHelloRetryRequestRandom = {
        0xCFU, 0x21U, 0xADU, 0x74U, 0xE5U, 0x9AU, 0x61U, 0x12U,
        0x7BU, 0x80U, 0x51U, 0x29U, 0x8CU, 0x60U, 0x9FU, 0x58U,
        0x24U, 0x94U, 0x0CU, 0x17U, 0x1EU, 0x65U, 0x24U, 0x4CU,
        0x55U, 0x5DU, 0x7AU, 0x62U, 0x56U, 0x25U, 0x6EU, 0x3DU};
    return random.size() == kHelloRetryRequestRandom.size() &&
           std::equal(random.begin(), random.end(), kHelloRetryRequestRandom.begin());
}

}  // namespace tls13_guard
