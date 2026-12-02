#include "u2f/der.hpp"

#include "p256_params.hpp"

namespace u2f::der {

namespace {

constexpr uint8_t kTagContextSpecific0 = 0xA0;

// 1.2.840.10045.2.1 (id-ecPublicKey) DER OID content.
constexpr std::array<uint8_t, 7> kOidEcPublicKey = {
    0x2A, 0x86, 0x48, 0xCE, 0x3D, 0x02, 0x01};

// 1.2.840.10045.3.1.7 (prime256v1 / secp256r1) DER OID content.
constexpr std::array<uint8_t, 8> kOidPrime256v1 = {
    0x2A, 0x86, 0x48, 0xCE, 0x3D, 0x03, 0x01, 0x07};

bool oid_content_equals(Bytes oid_content, const uint8_t* expected, std::size_t expected_size) {
    return oid_content.size() == expected_size &&
           internal::be_bytes_equal(oid_content.data(), expected, expected_size);
}

// Iterates the direct children of a SEQUENCE/SET TLV, enforcing that every
// child stays inside the container content.
class ChildCursor {
public:
    ChildCursor(Bytes input, const Tlv& container)
        : input_(input),
          cursor_(container.content_offset),
          end_(container.content_offset + container.content_size) {}

    bool next(Tlv& child, Error& error) {
        if (cursor_ >= end_) {
            return false;
        }
        if (!read_tlv(input_, cursor_, child, error)) {
            return false;
        }
        if (child.content_offset + child.content_size > end_) {
            error = Error::DerEncodingError;
            return false;
        }
        cursor_ += child.total_size;
        return true;
    }

    bool exhausted() const noexcept { return cursor_ >= end_; }

private:
    Bytes input_;
    std::size_t cursor_;
    std::size_t end_;
};

// Normalize a DER INTEGER content octet string into a fixed 32-byte big-endian
// scalar. Enforces DER minimal signing-byte rules.
bool normalize_integer(Bytes content, std::array<uint8_t, 32>& out, Error& error) {
    out.fill(0);
    if (content.empty()) {
        error = Error::SignatureEncodingError;
        return false;
    }

    const uint8_t* value = content.data();
    std::size_t length = content.size();

    // DER INTEGERs are signed. A leading 0x00 is only legal to force a
    // positive value when the next byte has the high bit set.
    if (value[0] == 0x00) {
        if (length == 1) {
            // Integer zero; ECDSA r/s must be nonzero, range check rejects it.
            return true;
        }
        if ((value[1] & 0x80u) == 0) {
            error = Error::SignatureEncodingError; // non-minimal INTEGER
            return false;
        }
        value += 1;
        length -= 1;
    }

    if (length > 32) {
        error = Error::SignatureEncodingError; // scalar exceeds P-256 width
        return false;
    }

    const std::size_t offset = 32u - length;
    for (std::size_t i = 0; i < length; ++i) {
        out[offset + i] = value[i];
    }
    return true;
}

// Validate a SubjectPublicKeyInfo TLV and return its P-256 point.
bool parse_spki(Bytes spki_bytes, P256PublicKey& out, Error& error) {
    Tlv spki{};
    if (!read_tlv(spki_bytes, 0, spki, error) || spki.tag != kTagSequence ||
        spki.total_size != spki_bytes.size()) {
        error = Error::CertificateStructureError;
        return false;
    }

    ChildCursor children(spki_bytes, spki);
    Tlv algorithm{};
    if (!children.next(algorithm, error) || algorithm.tag != kTagSequence) {
        error = Error::CertificateStructureError;
        return false;
    }

    Tlv public_key_bitstring{};
    if (!children.next(public_key_bitstring, error) ||
        public_key_bitstring.tag != kTagBitString) {
        error = Error::CertificateStructureError;
        return false;
    }
    if (!children.exhausted()) {
        error = Error::CertificateStructureError; // trailing SPKI fields
        return false;
    }

    // AlgorithmIdentifier ::= SEQUENCE { OID ecPublicKey, OID prime256v1 }
    ChildCursor alg_children(spki_bytes, algorithm);
    Tlv algorithm_oid{};
    if (!alg_children.next(algorithm_oid, error) || algorithm_oid.tag != kTagOid) {
        error = Error::CertificateStructureError;
        return false;
    }
    const Bytes oid_content =
        spki_bytes.subspan_view(algorithm_oid.content_offset, algorithm_oid.content_size);
    if (!oid_content_equals(oid_content, kOidEcPublicKey.data(), kOidEcPublicKey.size())) {
        error = Error::CertificateStructureError;
        return false;
    }

    Tlv curve_oid{};
    if (!alg_children.next(curve_oid, error) || curve_oid.tag != kTagOid) {
        error = Error::CertificateStructureError;
        return false;
    }
    const Bytes curve_content =
        spki_bytes.subspan_view(curve_oid.content_offset, curve_oid.content_size);
    if (!oid_content_equals(curve_content, kOidPrime256v1.data(), kOidPrime256v1.size()) ||
        !alg_children.exhausted()) {
        error = Error::CertificateStructureError; // only P-256 is supported
        return false;
    }

    // subjectPublicKey BIT STRING: first content octet is the unused-bits
    // count (must be 0), followed by the 65-byte uncompressed point.
    if (public_key_bitstring.content_size != 1 + 65) {
        error = Error::CertificateStructureError;
        return false;
    }
    const uint8_t* bit_content = spki_bytes.data() + public_key_bitstring.content_offset;
    if (bit_content[0] != 0x00 || bit_content[1] != 0x04) {
        error = Error::CertificateStructureError;
        return false;
    }
    for (std::size_t i = 0; i < 65; ++i) {
        out.bytes[i] = bit_content[1 + i];
    }
    if (!internal::p256_coordinate_in_field(out.bytes.data() + 1) ||
        !internal::p256_coordinate_in_field(out.bytes.data() + 33)) {
        error = Error::BadPublicKeyPoint;
        return false;
    }
    return true;
}

} // namespace

uint32_t read_be32(const uint8_t* pointer) noexcept {
    return (static_cast<uint32_t>(pointer[0]) << 24) |
           (static_cast<uint32_t>(pointer[1]) << 16) |
           (static_cast<uint32_t>(pointer[2]) << 8) |
           static_cast<uint32_t>(pointer[3]);
}

void write_be32(uint8_t* pointer, uint32_t value) noexcept {
    pointer[0] = static_cast<uint8_t>((value >> 24) & 0xFFu);
    pointer[1] = static_cast<uint8_t>((value >> 16) & 0xFFu);
    pointer[2] = static_cast<uint8_t>((value >> 8) & 0xFFu);
    pointer[3] = static_cast<uint8_t>(value & 0xFFu);
}

bool read_tlv(Bytes input, std::size_t offset, Tlv& out, Error& error) {
    out = Tlv{};
    if (offset > input.size()) {
        error = Error::TruncatedFrame;
        return false;
    }

    std::size_t position = offset;
    const uint8_t* base = input.data();

    out.start_offset = offset;

    if (position + 1 > input.size()) {
        error = Error::TruncatedFrame;
        return false;
    }
    out.tag = base[position];
    ++position;

    // High-tag-number form (tag byte low five bits == 0x1F) is not used by
    // any U2F DER structure we delimit; reject it rather than misparse.
    if ((out.tag & 0x1Fu) == 0x1Fu) {
        error = Error::DerEncodingError;
        return false;
    }

    if (position + 1 > input.size()) {
        error = Error::TruncatedFrame;
        return false;
    }
    const uint8_t first_length_byte = base[position];
    ++position;

    std::size_t content_size = 0;
    if (first_length_byte < 0x80u) {
        content_size = static_cast<std::size_t>(first_length_byte);
    } else if (first_length_byte == 0x80u) {
        error = Error::DerEncodingError; // BER indefinite length is invalid in DER
        return false;
    } else {
        const std::size_t length_octets = static_cast<std::size_t>(first_length_byte & 0x7Fu);
        if (length_octets == 0 || length_octets > sizeof(std::size_t)) {
            error = Error::DerEncodingError;
            return false;
        }
        if (position + length_octets > input.size()) {
            error = Error::TruncatedFrame;
            return false;
        }
        // DER requires minimal length encoding: the first length octet of a
        // long form must not itself be zero.
        if (base[position] == 0x00) {
            error = Error::DerEncodingError;
            return false;
        }
        for (std::size_t i = 0; i < length_octets; ++i) {
            // Guard against shift overflow on platforms where size_t is 64-bit
            // (a length that cannot represent a real buffer is malformed).
            if (content_size > (~static_cast<std::size_t>(0) >> 8)) {
                error = Error::DerEncodingError;
                return false;
            }
            content_size = (content_size << 8) | static_cast<std::size_t>(base[position]);
            ++position;
        }
    }

    const std::size_t header_size = position - offset;
    if (content_size > input.size() - position) {
        error = Error::TruncatedFrame;
        return false;
    }

    out.header_size = header_size;
    out.content_offset = position;
    out.content_size = content_size;
    out.total_size = header_size + content_size;
    return true;
}

bool read_tlv(Bytes input, Tlv& out, Error& error) {
    return read_tlv(input, 0, out, error);
}

bool parse_ecdsa_signature(Bytes signature_tlv, P256Signature& out, Error& error) {
    Tlv sequence{};
    if (!read_tlv(signature_tlv, 0, sequence, error)) {
        if (error == Error::DerEncodingError) {
            error = Error::SignatureEncodingError;
        }
        return false;
    }
    if (sequence.tag != kTagSequence || sequence.total_size != signature_tlv.size()) {
        error = Error::SignatureEncodingError;
        return false;
    }

    ChildCursor children(signature_tlv, sequence);
    Tlv r_integer{};
    if (!children.next(r_integer, error) || r_integer.tag != kTagInteger) {
        error = Error::SignatureEncodingError;
        return false;
    }
    Tlv s_integer{};
    if (!children.next(s_integer, error) || s_integer.tag != kTagInteger) {
        error = Error::SignatureEncodingError;
        return false;
    }
    if (!children.exhausted()) {
        error = Error::SignatureEncodingError; // extra DER values after s
        return false;
    }

    const Bytes r_content =
        signature_tlv.subspan_view(r_integer.content_offset, r_integer.content_size);
    const Bytes s_content =
        signature_tlv.subspan_view(s_integer.content_offset, s_integer.content_size);

    if (!normalize_integer(r_content, out.r, error) ||
        !normalize_integer(s_content, out.s, error)) {
        if (error == Error::SignatureEncodingError) {
            return false;
        }
        error = Error::SignatureEncodingError;
        return false;
    }

    // Reject zero scalars up front; the callback remains the authority on the
    // full ECDSA equation and curve range.
    if (!internal::p256_scalar_in_order(out.r.data()) ||
        !internal::p256_scalar_in_order(out.s.data())) {
        error = Error::SignatureEncodingError;
        return false;
    }
    return true;
}

bool extract_p256_public_key(Bytes certificate_der, P256PublicKey& out, Error& error) {
    Tlv certificate{};
    if (!read_tlv(certificate_der, 0, certificate, error) ||
        certificate.tag != kTagSequence || certificate.total_size != certificate_der.size()) {
        error = Error::CertificateStructureError;
        return false;
    }

    ChildCursor certificate_children(certificate_der, certificate);
    Tlv tbs{};
    if (!certificate_children.next(tbs, error) || tbs.tag != kTagSequence) {
        error = Error::CertificateStructureError;
        return false;
    }

    // Walk the TBSCertificate children. Optional `[0] EXPLICIT version`
    // (tag 0xA0) is skipped; the SubjectPublicKeyInfo is identified by its
    // strict AlgorithmIdentifier + BIT STRING shape so issuer/subject/validity
    // SEQUENCEs cannot be mistaken for it.
    ChildCursor tbs_children(certificate_der, tbs);
    Tlv candidate{};
    while (tbs_children.next(candidate, error)) {
        if (candidate.tag == kTagContextSpecific0) {
            continue; // explicit version
        }
        if (candidate.tag != kTagSequence) {
            continue;
        }
        P256PublicKey candidate_key{};
        Error candidate_error = Error::Ok;
        const Bytes spki_bytes =
            certificate_der.subspan_view(candidate.start_offset, candidate.total_size);
        if (parse_spki(spki_bytes, candidate_key, candidate_error)) {
            out = candidate_key;
            return true;
        }
        // A parse failure here means this SEQUENCE is not an SPKI; keep
        // scanning (Name/Validity are SEQUENCEs too). A hard DER framing error
        // aborts the walk.
        if (candidate_error == Error::DerEncodingError ||
            candidate_error == Error::TruncatedFrame) {
            error = candidate_error;
            return false;
        }
    }

    error = Error::CertificateStructureError;
    return false;
}

} // namespace u2f::der
