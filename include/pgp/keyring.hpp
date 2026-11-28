#pragma once

#include "pgp/error.hpp"
#include "pgp/packet.hpp"
#include "pgp/types.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace pgp {

struct PublicKeyInfo {
    bool is_subkey = false;
    std::uint8_t version = 0;
    std::uint32_t creation_time = 0;
    std::uint8_t algorithm = 0;
    std::uint64_t key_id = 0;
    std::array<std::uint8_t, 20> fingerprint{};
    std::size_t stream_offset = 0;

    [[nodiscard]] std::string fingerprint_hex() const;
};

struct SignatureSubpacket {
    bool critical = false;
    bool hashed = false;
    std::uint8_t type = 0;
    std::size_t stream_offset = 0;
    Bytes data;
};

struct SignatureInfo {
    std::uint8_t version = 0;
    std::uint8_t signature_type = 0;
    std::uint8_t public_key_algorithm = 0;
    std::uint8_t hash_algorithm = 0;
    std::size_t stream_offset = 0;

    bool has_creation_time = false;
    std::uint32_t creation_time = 0;
    bool has_key_expiration = false;
    std::uint32_t key_expiration = 0;
    bool has_key_flags = false;
    std::uint32_t key_flags = 0;
    bool has_issuer_key_id = false;
    std::uint64_t issuer_key_id = 0;
    bool has_issuer_fingerprint = false;
    std::uint8_t issuer_fingerprint_version = 0;
    std::array<std::uint8_t, 32> issuer_fingerprint{};
    std::size_t issuer_fingerprint_length = 0;

    std::vector<SignatureSubpacket> hashed_subpackets;
    std::vector<SignatureSubpacket> unhashed_subpackets;
    std::vector<SignatureInfo> embedded_signatures;
    std::vector<SignatureInfo> hashed_embedded_signatures;

    [[nodiscard]] bool issuer_matches(
        const std::array<std::uint8_t, 20>& fingerprint,
        std::uint64_t key_id) const noexcept;
};

struct SubkeyInfo {
    PublicKeyInfo key;
    std::vector<SignatureInfo> binding_signatures;
    bool signing_capable = false;
    bool has_primary_key_binding = false;
};

struct PrimaryKeyInfo {
    PublicKeyInfo key;
    std::vector<SignatureInfo> direct_signatures;
    std::vector<SubkeyInfo> subkeys;
};

struct KeyringOptions {
    bool require_primary_key_binding = true;
    std::uint32_t max_signature_nesting = 8;
};

struct KeyringReport {
    std::vector<PrimaryKeyInfo> keys;
    std::vector<Error> errors;

    [[nodiscard]] bool ok() const noexcept { return errors.empty(); }
    [[nodiscard]] bool contains(ErrorCode code) const noexcept;
    [[nodiscard]] const Error* first(ErrorCode code = ErrorCode::Ok) const noexcept;
};

[[nodiscard]] bool parse_public_key_packet(const Packet& packet, PublicKeyInfo& key,
                                           Error* error = nullptr);

[[nodiscard]] bool parse_signature_packet(
    const Packet& packet, SignatureInfo& signature, Error* error = nullptr,
    std::uint32_t max_nesting = 8);

[[nodiscard]] KeyringReport parse_keyring(
    const std::vector<Packet>& packets, const KeyringOptions& options = KeyringOptions{});

[[nodiscard]] KeyringReport parse_keyring(
    ByteView input, const PacketLimits& limits = PacketLimits{},
    const KeyringOptions& options = KeyringOptions{});

[[nodiscard]] inline KeyringReport parse_keyring(
    const Bytes& input, const PacketLimits& limits = PacketLimits{},
    const KeyringOptions& options = KeyringOptions{}) {
    return parse_keyring(ByteView(input), limits, options);
}

}  // namespace pgp
