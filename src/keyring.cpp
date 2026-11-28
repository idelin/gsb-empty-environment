#include "pgp/keyring.hpp"

#include "pgp/crypto.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <string>
#include <utility>
#include <vector>

namespace pgp {
namespace {

class Cursor {
public:
    Cursor(ByteView input, std::size_t base_offset)
        : input_(input), base_offset_(base_offset) {}

    [[nodiscard]] std::size_t position() const noexcept { return position_; }
    [[nodiscard]] std::size_t remaining() const noexcept {
        return input_.size - position_;
    }
    [[nodiscard]] bool empty() const noexcept { return remaining() == 0U; }
    [[nodiscard]] std::size_t absolute_position() const noexcept {
        return base_offset_ + position_;
    }
    [[nodiscard]] const std::uint8_t* current() const noexcept {
        return input_.data + position_;
    }

    bool read_u8(std::uint8_t& value) noexcept {
        if (remaining() < 1U) {
            return false;
        }
        value = input_.data[position_];
        ++position_;
        return true;
    }

    bool read_u16(std::uint16_t& value) noexcept {
        if (remaining() < 2U) {
            return false;
        }
        value = static_cast<std::uint16_t>(
            (static_cast<std::uint16_t>(input_.data[position_]) << 8U) |
            static_cast<std::uint16_t>(input_.data[position_ + 1U]));
        position_ += 2U;
        return true;
    }

    bool read_u32(std::uint32_t& value) noexcept {
        if (remaining() < 4U) {
            return false;
        }
        value = (static_cast<std::uint32_t>(input_.data[position_]) << 24U) |
                (static_cast<std::uint32_t>(input_.data[position_ + 1U]) << 16U) |
                (static_cast<std::uint32_t>(input_.data[position_ + 2U]) << 8U) |
                static_cast<std::uint32_t>(input_.data[position_ + 3U]);
        position_ += 4U;
        return true;
    }

    bool read_u64(std::uint64_t& value) noexcept {
        std::uint32_t high = 0;
        std::uint32_t low = 0;
        if (!read_u32(high) || !read_u32(low)) {
            return false;
        }
        value = (static_cast<std::uint64_t>(high) << 32U) |
                static_cast<std::uint64_t>(low);
        return true;
    }

    bool skip(std::size_t count) noexcept {
        if (count > remaining()) {
            return false;
        }
        position_ += count;
        return true;
    }

private:
    ByteView input_;
    std::size_t base_offset_ = 0;
    std::size_t position_ = 0;
};

bool read_mpi(Cursor& cursor, std::size_t packet_offset, Error& error) {
    std::uint16_t bits = 0;
    if (!cursor.read_u16(bits)) {
        error = make_error(ErrorCode::InvalidPublicKeyPacket,
                           cursor.absolute_position(),
                           "truncated MPI bit length");
        return false;
    }
    const std::uint32_t byte_count =
        (static_cast<std::uint32_t>(bits) + 7U) / 8U;
    if (byte_count > cursor.remaining()) {
        error = make_error(ErrorCode::InvalidPublicKeyPacket,
                           cursor.absolute_position(), "truncated MPI value");
        return false;
    }
    if (!cursor.skip(static_cast<std::size_t>(byte_count))) {
        error = make_error(ErrorCode::InvalidPublicKeyPacket,
                           packet_offset, "truncated MPI value");
        return false;
    }
    return true;
}

bool read_oid(Cursor& cursor, std::size_t packet_offset, Error& error) {
    std::uint8_t length = 0;
    if (!cursor.read_u8(length) || length == 0U) {
        error = make_error(ErrorCode::InvalidPublicKeyPacket,
                           cursor.absolute_position(),
                           "invalid curve OID length");
        return false;
    }
    if (!cursor.skip(length)) {
        error = make_error(ErrorCode::InvalidPublicKeyPacket, packet_offset,
                           "truncated curve OID");
        return false;
    }
    return true;
}

bool parse_algorithm_material(Cursor& cursor, std::uint8_t algorithm,
                              std::size_t packet_offset, Error& error) {
    switch (algorithm) {
        case 1:
        case 2:
        case 3:
            return read_mpi(cursor, packet_offset, error) &&
                   read_mpi(cursor, packet_offset, error);
        case 16:
        case 20:
            return read_mpi(cursor, packet_offset, error) &&
                   read_mpi(cursor, packet_offset, error) &&
                   read_mpi(cursor, packet_offset, error);
        case 17:
            return read_mpi(cursor, packet_offset, error) &&
                   read_mpi(cursor, packet_offset, error) &&
                   read_mpi(cursor, packet_offset, error) &&
                   read_mpi(cursor, packet_offset, error);
        case 18: {
            if (!read_oid(cursor, packet_offset, error) ||
                !read_mpi(cursor, packet_offset, error)) {
                return false;
            }
            std::uint8_t kdf_length = 0;
            if (!cursor.read_u8(kdf_length) || !cursor.skip(kdf_length)) {
                error = make_error(ErrorCode::InvalidPublicKeyPacket,
                                   cursor.absolute_position(),
                                   "truncated ECDH KDF parameters");
                return false;
            }
            return true;
        }
        case 19:
        case 22:
            return read_oid(cursor, packet_offset, error) &&
                   read_mpi(cursor, packet_offset, error);
        default:
            error = make_error(ErrorCode::UnsupportedKeyAlgorithm,
                               cursor.absolute_position(),
                               "unsupported v4 public-key algorithm");
            return false;
    }
}

bool read_subpacket_length(Cursor& cursor, std::uint32_t& length,
                           Error& error) {
    std::uint8_t first = 0;
    if (!cursor.read_u8(first)) {
        error = make_error(ErrorCode::InvalidSignatureSubpacket,
                           cursor.absolute_position(),
                           "truncated signature subpacket length");
        return false;
    }
    if (first < 192U) {
        length = first;
    } else if (first < 255U) {
        std::uint8_t second = 0;
        if (!cursor.read_u8(second)) {
            error = make_error(ErrorCode::InvalidSignatureSubpacket,
                               cursor.absolute_position(),
                               "truncated two-octet subpacket length");
            return false;
        }
        length = (static_cast<std::uint32_t>(first - 192U) << 8U) +
                 static_cast<std::uint32_t>(second) + 192U;
    } else {
        if (!cursor.read_u32(length)) {
            error = make_error(ErrorCode::InvalidSignatureSubpacket,
                               cursor.absolute_position(),
                               "truncated five-octet subpacket length");
            return false;
        }
    }
    if (length == 0U) {
        error = make_error(ErrorCode::InvalidSignatureSubpacket,
                           cursor.absolute_position(),
                           "zero-length signature subpacket");
        return false;
    }
    return true;
}

bool parse_signature_body(ByteView body, std::size_t base_offset,
                          SignatureInfo& signature, Error& error,
                          std::uint32_t depth, std::uint32_t max_nesting);

bool parse_subpacket(const SignatureSubpacket& subpacket,
                     SignatureInfo& signature, Error& error,
                     std::uint32_t depth, std::uint32_t max_nesting) {
    const ByteView data(subpacket.data);
    switch (subpacket.type) {
        case 2:
            if (data.size != 4U) {
                error = make_error(ErrorCode::InvalidSignatureSubpacket,
                                   subpacket.stream_offset,
                                   "creation time must be four octets");
                return false;
            }
            signature.has_creation_time = true;
            signature.creation_time =
                (static_cast<std::uint32_t>(data[0]) << 24U) |
                (static_cast<std::uint32_t>(data[1]) << 16U) |
                (static_cast<std::uint32_t>(data[2]) << 8U) |
                static_cast<std::uint32_t>(data[3]);
            return true;
        case 9:
            if (data.size != 4U) {
                error = make_error(ErrorCode::InvalidSignatureSubpacket,
                                   subpacket.stream_offset,
                                   "key expiration must be four octets");
                return false;
            }
            signature.has_key_expiration = true;
            signature.key_expiration =
                (static_cast<std::uint32_t>(data[0]) << 24U) |
                (static_cast<std::uint32_t>(data[1]) << 16U) |
                (static_cast<std::uint32_t>(data[2]) << 8U) |
                static_cast<std::uint32_t>(data[3]);
            return true;
        case 16:
            if (data.size != 8U) {
                error = make_error(ErrorCode::InvalidSignatureSubpacket,
                                   subpacket.stream_offset,
                                   "issuer key ID must be eight octets");
                return false;
            }
            signature.has_issuer_key_id = true;
            signature.issuer_key_id = 0;
            for (std::size_t i = 0; i < 8U; ++i) {
                signature.issuer_key_id =
                    (signature.issuer_key_id << 8U) |
                    static_cast<std::uint64_t>(data[i]);
            }
            return true;
        case 27: {
            if (data.empty()) {
                error = make_error(ErrorCode::InvalidSignatureSubpacket,
                                   subpacket.stream_offset,
                                   "key flags subpacket is empty");
                return false;
            }
            signature.has_key_flags = true;
            signature.key_flags = 0;
            const std::size_t flag_bytes = std::min<std::size_t>(data.size, 4U);
            for (std::size_t i = 0; i < flag_bytes; ++i) {
                signature.key_flags |=
                    static_cast<std::uint32_t>(data[i]) << (i * 8U);
            }
            return true;
        }
        case 32: {
            if (depth >= max_nesting) {
                error = make_error(ErrorCode::InvalidSignatureSubpacket,
                                   subpacket.stream_offset,
                                   "embedded signature nesting limit exceeded");
                return false;
            }
            SignatureInfo embedded;
            if (!parse_signature_body(data, subpacket.stream_offset, embedded,
                                      error, depth + 1U, max_nesting)) {
                return false;
            }
            signature.embedded_signatures.push_back(std::move(embedded));
            if (subpacket.hashed) {
                signature.hashed_embedded_signatures.push_back(
                    signature.embedded_signatures.back());
            }
            return true;
        }
        case 33: {
            if (data.empty()) {
                error = make_error(ErrorCode::InvalidSignatureSubpacket,
                                   subpacket.stream_offset,
                                   "issuer fingerprint is empty");
                return false;
            }
            const std::uint8_t version = data[0];
            std::size_t fingerprint_length = 0;
            if (version == 4U) {
                fingerprint_length = 20U;
            } else if (version == 6U) {
                fingerprint_length = 32U;
            } else {
                error = make_error(ErrorCode::InvalidSignatureSubpacket,
                                   subpacket.stream_offset,
                                   "unsupported issuer fingerprint version");
                return false;
            }
            if (data.size != fingerprint_length + 1U) {
                error = make_error(ErrorCode::InvalidSignatureSubpacket,
                                   subpacket.stream_offset,
                                   "issuer fingerprint has wrong length");
                return false;
            }
            signature.has_issuer_fingerprint = true;
            signature.issuer_fingerprint_version = version;
            signature.issuer_fingerprint_length = fingerprint_length;
            signature.issuer_fingerprint.fill(0);
            std::copy(data.data + 1U, data.data + data.size,
                      signature.issuer_fingerprint.begin());
            return true;
        }
        default:
            return true;
    }
}

bool parse_subpacket_region(ByteView region, std::size_t base_offset,
                            bool hashed, SignatureInfo& signature,
                            Error& error, std::uint32_t depth,
                            std::uint32_t max_nesting) {
    Cursor cursor(region, base_offset);
    while (!cursor.empty()) {
        const std::size_t subpacket_start = cursor.absolute_position();
        std::uint32_t encoded_length = 0;
        if (!read_subpacket_length(cursor, encoded_length, error)) {
            return false;
        }
        if (encoded_length > cursor.remaining()) {
            error = make_error(ErrorCode::InvalidSignatureSubpacket,
                               subpacket_start,
                               "signature subpacket exceeds its region");
            return false;
        }
        std::uint8_t type_octet = 0;
        if (!cursor.read_u8(type_octet)) {
            error = make_error(ErrorCode::InvalidSignatureSubpacket,
                               subpacket_start,
                               "missing signature subpacket type");
            return false;
        }
        SignatureSubpacket subpacket;
        subpacket.hashed = hashed;
        subpacket.critical = (type_octet & 0x80U) != 0U;
        subpacket.type = static_cast<std::uint8_t>(type_octet & 0x7FU);
        subpacket.stream_offset = subpacket_start;
        const std::size_t payload_length =
            static_cast<std::size_t>(encoded_length) - 1U;
        subpacket.data.assign(cursor.current(),
                              cursor.current() + payload_length);
        cursor.skip(payload_length);

        if (!parse_subpacket(subpacket, signature, error, depth, max_nesting)) {
            return false;
        }
        if (hashed) {
            signature.hashed_subpackets.push_back(std::move(subpacket));
        } else {
            signature.unhashed_subpackets.push_back(std::move(subpacket));
        }
    }
    return true;
}

bool parse_signature_body(ByteView body, std::size_t base_offset,
                          SignatureInfo& signature, Error& error,
                          std::uint32_t depth, std::uint32_t max_nesting) {
    Cursor cursor(body, base_offset);
    signature = SignatureInfo{};
    signature.stream_offset = base_offset;
    if (!cursor.read_u8(signature.version) ||
        !cursor.read_u8(signature.signature_type) ||
        !cursor.read_u8(signature.public_key_algorithm) ||
        !cursor.read_u8(signature.hash_algorithm)) {
        error = make_error(ErrorCode::InvalidSignaturePacket,
                           cursor.absolute_position(),
                           "truncated v4 signature header");
        return false;
    }
    if (signature.version != 4U) {
        error = make_error(ErrorCode::InvalidSignaturePacket,
                           signature.stream_offset,
                           "only v4 signatures are supported");
        return false;
    }

    std::uint16_t hashed_length = 0;
    if (!cursor.read_u16(hashed_length)) {
        error = make_error(ErrorCode::InvalidSignaturePacket,
                           cursor.absolute_position(),
                           "missing hashed subpacket length");
        return false;
    }
    if (static_cast<std::size_t>(hashed_length) > cursor.remaining()) {
        error = make_error(ErrorCode::InvalidSignaturePacket,
                           cursor.absolute_position(),
                           "hashed subpacket region is truncated");
        return false;
    }
    const std::size_t hashed_offset = cursor.absolute_position();
    if (!parse_subpacket_region(
            ByteView(cursor.current(), hashed_length), hashed_offset, true,
            signature, error, depth, max_nesting)) {
        return false;
    }
    cursor.skip(hashed_length);

    std::uint16_t unhashed_length = 0;
    if (!cursor.read_u16(unhashed_length)) {
        error = make_error(ErrorCode::InvalidSignaturePacket,
                           cursor.absolute_position(),
                           "missing unhashed subpacket length");
        return false;
    }
    if (static_cast<std::size_t>(unhashed_length) > cursor.remaining()) {
        error = make_error(ErrorCode::InvalidSignaturePacket,
                           cursor.absolute_position(),
                           "unhashed subpacket region is truncated");
        return false;
    }
    const std::size_t unhashed_offset = cursor.absolute_position();
    if (!parse_subpacket_region(
            ByteView(cursor.current(), unhashed_length), unhashed_offset,
            false, signature, error, depth, max_nesting)) {
        return false;
    }
    cursor.skip(unhashed_length);

    if (cursor.remaining() < 2U) {
        error = make_error(ErrorCode::InvalidSignaturePacket,
                           cursor.absolute_position(),
                           "signature trailer is truncated");
        return false;
    }
    cursor.skip(2U);
    return true;
}

bool is_sensitive_unhashed_subpacket(std::uint8_t type) noexcept {
    return type == 2U || type == 9U || type == 27U || type == 32U;
}

bool is_weak_hash(std::uint8_t algorithm) noexcept {
    return algorithm == 0U || algorithm == 1U;
}

bool validate_hashed_policy(const SignatureInfo& signature,
                            KeyringReport& report) {
    bool valid = true;
    if (is_weak_hash(signature.hash_algorithm)) {
        report.errors.push_back(make_error(
            ErrorCode::WEAK_HASH_ALGORITHM, signature.stream_offset,
            "deprecated hash algorithm in signature packet"));
        valid = false;
    }
    for (const SignatureSubpacket& subpacket :
         signature.unhashed_subpackets) {
        if (is_sensitive_unhashed_subpacket(subpacket.type)) {
            report.errors.push_back(make_error(
                ErrorCode::UnhashedCriticalSubpacket,
                subpacket.stream_offset,
                "security-sensitive subpacket must be in hashed area"));
            valid = false;
        }
    }
    for (const SignatureInfo& embedded :
         signature.embedded_signatures) {
        if (!validate_hashed_policy(embedded, report)) {
            valid = false;
        }
    }
    return valid;
}

std::uint32_t hashed_key_flags(const SignatureInfo& signature) noexcept {
    std::uint32_t flags = 0;
    for (const SignatureSubpacket& subpacket :
         signature.hashed_subpackets) {
        if (subpacket.type == 27U) {
            const std::size_t flag_bytes =
                std::min<std::size_t>(subpacket.data.size(), 4U);
            for (std::size_t i = 0; i < flag_bytes; ++i) {
                flags |= static_cast<std::uint32_t>(subpacket.data[i])
                         << (i * 8U);
            }
        }
    }
    return flags;
}

bool validate_subkey_binding(const SignatureInfo& binding,
                             const PublicKeyInfo& primary,
                             const PublicKeyInfo& subkey,
                             SubkeyInfo& subkey_info,
                             KeyringReport& report,
                             bool require_primary_key_binding) {
    bool valid = true;
    if (!binding.issuer_matches(primary.fingerprint, primary.key_id)) {
        report.errors.push_back(make_error(
            ErrorCode::InvalidSubkeyBindingSignature,
            binding.stream_offset,
            "subkey binding signature issuer does not match primary key"));
        valid = false;
    }

    const std::uint32_t flags = hashed_key_flags(binding);
    if ((flags & 0x02U) != 0U) {
        subkey_info.signing_capable = true;
        bool found_reverse_binding = false;
        for (const SignatureInfo& embedded :
             binding.hashed_embedded_signatures) {
            if (embedded.signature_type != 0x19U) {
                continue;
            }
            if (!embedded.issuer_matches(subkey.fingerprint,
                                         subkey.key_id)) {
                report.errors.push_back(make_error(
                    ErrorCode::InvalidPrimaryKeyBindingSignature,
                    embedded.stream_offset,
                    "embedded 0x19 signature was not issued by the subkey"));
                valid = false;
                continue;
            }
            found_reverse_binding = true;
        }
        if (found_reverse_binding) {
            subkey_info.has_primary_key_binding = true;
        } else if (require_primary_key_binding) {
            report.errors.push_back(make_error(
                ErrorCode::MissingPrimaryKeyBindingSignature,
                binding.stream_offset,
                "signing-capable subkey lacks embedded 0x19 "
                "Primary Key Binding Signature"));
            valid = false;
        }
    }
    return valid;
}

}  // namespace

std::string PublicKeyInfo::fingerprint_hex() const {
    return to_hex(ByteView(fingerprint.data(), fingerprint.size()));
}

bool SignatureInfo::issuer_matches(
    const std::array<std::uint8_t, 20>& fingerprint,
    std::uint64_t key_id) const noexcept {
    bool checked = false;
    if (has_issuer_fingerprint) {
        if (issuer_fingerprint_version != 4U ||
            issuer_fingerprint_length != 20U) {
            return false;
        }
        checked = true;
        if (!std::equal(fingerprint.begin(), fingerprint.end(),
                        issuer_fingerprint.begin())) {
            return false;
        }
    }
    if (has_issuer_key_id) {
        checked = true;
        if (issuer_key_id != key_id) {
            return false;
        }
    }
    return checked || (!has_issuer_fingerprint && !has_issuer_key_id);
}

bool parse_public_key_packet(const Packet& packet, PublicKeyInfo& key,
                             Error* error) {
    if (packet.tag != PacketTag::PublicKey &&
        packet.tag != PacketTag::PublicSubkey) {
        if (error != nullptr) {
            *error = make_error(ErrorCode::InvalidPublicKeyPacket,
                                packet.stream_offset,
                                "packet is not a public key or subkey");
        }
        return false;
    }
    if (packet.body.size() > 0xFFFFU) {
        if (error != nullptr) {
            *error = make_error(ErrorCode::FingerprintLengthOverflow,
                                packet.stream_offset,
                                "v4 key body exceeds 16-bit fingerprint length");
        }
        return false;
    }

    Cursor cursor(ByteView(packet.body), packet.stream_offset);
    PublicKeyInfo parsed;
    parsed.is_subkey = packet.tag == PacketTag::PublicSubkey;
    parsed.stream_offset = packet.stream_offset;
    if (!cursor.read_u8(parsed.version)) {
        if (error != nullptr) {
            *error = make_error(ErrorCode::InvalidPublicKeyPacket,
                                packet.stream_offset,
                                "truncated public key packet");
        }
        return false;
    }
    if (parsed.version != 4U) {
        if (error != nullptr) {
            *error = make_error(ErrorCode::UnsupportedKeyVersion,
                                packet.stream_offset,
                                "only v4 public keys are supported");
        }
        return false;
    }
    if (!cursor.read_u32(parsed.creation_time) ||
        !cursor.read_u8(parsed.algorithm)) {
        if (error != nullptr) {
            *error = make_error(ErrorCode::InvalidPublicKeyPacket,
                                cursor.absolute_position(),
                                "truncated v4 public key header");
        }
        return false;
    }

    Error material_error;
    if (!parse_algorithm_material(cursor, parsed.algorithm,
                                  packet.stream_offset, material_error)) {
        if (error != nullptr) {
            *error = material_error;
        }
        return false;
    }
    if (!cursor.empty()) {
        if (error != nullptr) {
            *error = make_error(ErrorCode::InvalidPublicKeyPacket,
                                cursor.absolute_position(),
                                "trailing bytes after public key material");
        }
        return false;
    }

    Bytes fingerprint_input;
    fingerprint_input.reserve(3U + packet.body.size());
    fingerprint_input.push_back(0x99U);
    fingerprint_input.push_back(
        static_cast<std::uint8_t>((packet.body.size() >> 8U) & 0xFFU));
    fingerprint_input.push_back(
        static_cast<std::uint8_t>(packet.body.size() & 0xFFU));
    fingerprint_input.insert(fingerprint_input.end(), packet.body.begin(),
                             packet.body.end());
    const Sha1Digest digest = sha1(ByteView(fingerprint_input));
    parsed.fingerprint = digest.bytes;
    parsed.key_id = 0;
    for (std::size_t i = 12U; i < digest.bytes.size(); ++i) {
        parsed.key_id = (parsed.key_id << 8U) |
                        static_cast<std::uint64_t>(digest.bytes[i]);
    }

    key = parsed;
    if (error != nullptr) {
        *error = Error{};
    }
    return true;
}

bool parse_signature_packet(const Packet& packet, SignatureInfo& signature,
                            Error* error, std::uint32_t max_nesting) {
    if (packet.tag != PacketTag::Signature) {
        if (error != nullptr) {
            *error = make_error(ErrorCode::InvalidSignaturePacket,
                                packet.stream_offset,
                                "packet is not a signature packet");
        }
        return false;
    }
    Error parse_error;
    if (!parse_signature_body(ByteView(packet.body), packet.stream_offset,
                              signature, parse_error, 0U, max_nesting)) {
        if (error != nullptr) {
            *error = parse_error;
        }
        return false;
    }
    if (error != nullptr) {
        *error = Error{};
    }
    return true;
}

bool KeyringReport::contains(ErrorCode code) const noexcept {
    return std::any_of(errors.begin(), errors.end(),
                       [code](const Error& error) {
                           return error.code == code;
                       });
}

const Error* KeyringReport::first(ErrorCode code) const noexcept {
    for (const Error& error : errors) {
        if (code == ErrorCode::Ok || error.code == code) {
            return &error;
        }
    }
    return nullptr;
}

KeyringReport parse_keyring(const std::vector<Packet>& packets,
                            const KeyringOptions& options) {
    KeyringReport report;
    std::size_t primary_index = 0;
    std::size_t subkey_index = 0;
    bool have_primary = false;
    bool target_is_subkey = false;

    for (const Packet& packet : packets) {
        if (packet.tag == PacketTag::PublicKey) {
            PublicKeyInfo primary;
            Error parse_error;
            if (!parse_public_key_packet(packet, primary, &parse_error)) {
                report.errors.push_back(std::move(parse_error));
                have_primary = false;
                target_is_subkey = false;
                continue;
            }
            PrimaryKeyInfo record;
            record.key = primary;
            report.keys.push_back(std::move(record));
            primary_index = report.keys.size() - 1U;
            have_primary = true;
            target_is_subkey = false;
            continue;
        }

        if (packet.tag == PacketTag::PublicSubkey) {
            PublicKeyInfo subkey;
            Error parse_error;
            if (!parse_public_key_packet(packet, subkey, &parse_error)) {
                report.errors.push_back(std::move(parse_error));
                target_is_subkey = false;
                continue;
            }
            if (!have_primary) {
                report.errors.push_back(make_error(
                    ErrorCode::OrphanSubkey, packet.stream_offset,
                    "public subkey appears before any primary key"));
                target_is_subkey = false;
                continue;
            }
            SubkeyInfo record;
            record.key = subkey;
            report.keys[primary_index].subkeys.push_back(std::move(record));
            subkey_index = report.keys[primary_index].subkeys.size() - 1U;
            target_is_subkey = true;
            continue;
        }

        if (packet.tag == PacketTag::UserId ||
            packet.tag == PacketTag::UserAttribute) {
            if (have_primary) {
                target_is_subkey = false;
            }
            continue;
        }

        if (packet.tag != PacketTag::Signature) {
            continue;
        }

        SignatureInfo signature;
        Error parse_error;
        if (!parse_signature_packet(packet, signature, &parse_error,
                                    options.max_signature_nesting)) {
            report.errors.push_back(std::move(parse_error));
            continue;
        }
        if (!have_primary) {
            report.errors.push_back(make_error(
                ErrorCode::SignatureWithoutKey, packet.stream_offset,
                "signature appears before any primary key"));
            continue;
        }

        validate_hashed_policy(signature, report);
        PrimaryKeyInfo& primary = report.keys[primary_index];
        if (target_is_subkey) {
            SubkeyInfo& subkey = primary.subkeys[subkey_index];
            if (signature.signature_type == 0x18U) {
                subkey.binding_signatures.push_back(signature);
                validate_subkey_binding(signature, primary.key, subkey.key,
                                        subkey, report,
                                        options.require_primary_key_binding);
            }
        } else {
            primary.direct_signatures.push_back(std::move(signature));
        }
    }

    for (PrimaryKeyInfo& primary : report.keys) {
        for (SubkeyInfo& subkey : primary.subkeys) {
            if (subkey.binding_signatures.empty()) {
                report.errors.push_back(make_error(
                    ErrorCode::InvalidSubkeyBindingSignature,
                    subkey.key.stream_offset,
                    "subkey has no Subkey Binding Signature"));
            }
        }
    }

    return report;
}

KeyringReport parse_keyring(ByteView input, const PacketLimits& limits,
                            const KeyringOptions& options) {
    PacketStreamResult stream = parse_packet_stream(input, limits);
    if (!stream.ok()) {
        KeyringReport report;
        report.errors.push_back(std::move(stream.error));
        return report;
    }
    return parse_keyring(stream.packets, options);
}

}  // namespace pgp
