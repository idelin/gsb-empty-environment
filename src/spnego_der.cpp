#include "spnego/spnego.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <limits>
#include <string>
#include <vector>

namespace spnego {

namespace {

struct TlvView {
    std::uint8_t tag;
    std::size_t offset;
    std::size_t content_offset;
    std::size_t length;
    std::size_t end;
};

class DerCursor {
public:
    DerCursor(const Bytes& data, std::size_t begin, std::size_t end)
        : data_(data), position_(begin), end_(end) {}

    std::size_t position() const noexcept { return position_; }
    bool eof() const noexcept { return position_ >= end_; }

    std::uint8_t readByte(SpnegoErrorCode code = SpnegoErrorCode::TruncatedTlv) {
        if (position_ >= end_) {
            throw SpnegoParseError(code, "DER TLV is truncated", position_);
        }
        return data_[position_++];
    }

    std::size_t readLength() {
        const std::size_t length_offset = position_;
        const std::uint8_t first = readByte(SpnegoErrorCode::InvalidDerLength);
        if ((first & 0x80U) == 0) {
            return static_cast<std::size_t>(first);
        }

        const unsigned int octet_count = static_cast<unsigned int>(first & 0x7FU);
        if (octet_count == 0) {
            throw SpnegoParseError(SpnegoErrorCode::IndefiniteLengthEncoding,
                                   "indefinite DER length is not permitted", length_offset);
        }
        if (octet_count > sizeof(std::size_t)) {
            throw SpnegoParseError(SpnegoErrorCode::InvalidDerLength,
                                   "DER length is too large", length_offset);
        }
        if (octet_count > end_ - position_) {
            throw SpnegoParseError(SpnegoErrorCode::TruncatedTlv,
                                   "DER length octets are truncated", length_offset);
        }

        std::size_t length = 0;
        for (unsigned int index = 0; index < octet_count; ++index) {
            const std::uint8_t octet = readByte(SpnegoErrorCode::InvalidDerLength);
            if (index == 0 && octet == 0) {
                throw SpnegoParseError(SpnegoErrorCode::NonMinimalLength,
                                       "long-form DER length has a leading zero octet",
                                       position_ - 1);
            }
            if (length > (std::numeric_limits<std::size_t>::max() >> 8U)) {
                throw SpnegoParseError(SpnegoErrorCode::InvalidDerLength,
                                       "DER length overflows size_t", position_);
            }
            length = (length << 8U) | static_cast<std::size_t>(octet);
        }

        if (length < 128U) {
            throw SpnegoParseError(SpnegoErrorCode::NonMinimalLength,
                                   "DER length must use the short form for values below 128",
                                   length_offset);
        }
        return length;
    }

    TlvView readTlv() {
        const std::size_t offset = position_;
        const std::uint8_t tag = readByte();
        const std::size_t length = readLength();
        const std::size_t content_offset = position_;
        if (length > end_ - content_offset) {
            throw SpnegoParseError(SpnegoErrorCode::TruncatedTlv,
                                   "DER TLV content is truncated", offset);
        }
        position_ = content_offset + length;
        return TlvView{tag, offset, content_offset, length, position_};
    }

    void expectEnd(SpnegoErrorCode code = SpnegoErrorCode::TrailingBytes) {
        if (!eof()) {
            throw SpnegoParseError(code, "trailing bytes remain after DER value", position_);
        }
    }

private:
    const Bytes& data_;
    std::size_t position_;
    std::size_t end_;
};

Bytes encodeBase128(std::uint64_t value) {
    if (value == 0) {
        return Bytes{0x00};
    }

    Bytes chunks;
    while (value != 0) {
        chunks.push_back(static_cast<std::uint8_t>(value & 0x7FU));
        value >>= 7U;
    }
    std::reverse(chunks.begin(), chunks.end());

    Bytes encoded;
    encoded.reserve(chunks.size());
    for (std::size_t index = 0; index < chunks.size(); ++index) {
        std::uint8_t octet = chunks[index];
        if (index + 1U < chunks.size()) {
            octet |= 0x80U;
        }
        encoded.push_back(octet);
    }
    return encoded;
}

std::uint64_t readBase128Subidentifier(DerCursor& cursor, std::size_t value_offset) {
    std::uint64_t value = 0;
    bool first_octet = true;

    while (true) {
        const std::uint8_t octet = cursor.readByte(SpnegoErrorCode::InvalidOidEncoding);
        if (first_octet && octet == 0x80U) {
            throw SpnegoParseError(SpnegoErrorCode::InvalidOidEncoding,
                                   "OID subidentifier uses a non-minimal leading 0x80 octet",
                                   value_offset);
        }
        first_octet = false;

        if (value > (std::numeric_limits<std::uint64_t>::max() >> 7U)) {
            throw SpnegoParseError(SpnegoErrorCode::InvalidOidEncoding,
                                   "OID subidentifier overflows uint64", value_offset);
        }
        value = (value << 7U) | static_cast<std::uint64_t>(octet & 0x7FU);

        if ((octet & 0x80U) == 0) {
            return value;
        }
    }
}

Oid decodeOidTlv(const TlvView& tlv, const Bytes& wire) {
    if (tlv.tag != kDerTagOid) {
        throw SpnegoParseError(SpnegoErrorCode::InvalidTag, "expected OBJECT IDENTIFIER tag",
                               tlv.offset);
    }
    if (tlv.length == 0) {
        throw SpnegoParseError(SpnegoErrorCode::InvalidOidEncoding,
                               "OBJECT IDENTIFIER content is empty", tlv.content_offset);
    }

    DerCursor cursor(wire, tlv.content_offset, tlv.end);
    const std::uint64_t first_combined =
        readBase128Subidentifier(cursor, tlv.content_offset);

    std::vector<std::uint64_t> arcs;
    if (first_combined < 40U) {
        arcs.push_back(0);
        arcs.push_back(first_combined);
    } else if (first_combined < 80U) {
        arcs.push_back(1);
        arcs.push_back(first_combined - 40U);
    } else {
        arcs.push_back(2);
        arcs.push_back(first_combined - 80U);
    }

    while (!cursor.eof()) {
        const std::size_t offset = cursor.position();
        arcs.push_back(readBase128Subidentifier(cursor, offset));
    }

    Oid oid;
    oid.content.assign(wire.begin() + static_cast<std::ptrdiff_t>(tlv.content_offset),
                       wire.begin() + static_cast<std::ptrdiff_t>(tlv.end));
    oid.tlv.assign(wire.begin() + static_cast<std::ptrdiff_t>(tlv.offset),
                   wire.begin() + static_cast<std::ptrdiff_t>(tlv.end));

    for (std::size_t index = 0; index < arcs.size(); ++index) {
        if (index != 0) {
            oid.dotted.push_back('.');
        }
        oid.dotted += std::to_string(arcs[index]);
    }
    return oid;
}

Bytes encodeContextExplicit(unsigned int tag_number, const Bytes& inner_tlv) {
    return encodeDerTlv(static_cast<std::uint8_t>(0x80U | 0x20U | tag_number), inner_tlv);
}

void appendBytes(Bytes& destination, const Bytes& source) {
    destination.insert(destination.end(), source.begin(), source.end());
}

Bytes encodeOctetString(const Bytes& value) {
    return encodeDerTlv(kDerTagOctetString, value);
}

Bytes encodeEnumerated(NegState state) {
    return encodeDerTlv(kDerTagEnumerated, Bytes{static_cast<std::uint8_t>(state)});
}

void validateContextFieldTag(const TlvView& field, bool seen_tags[4], int& last_tag) {
    if ((field.tag & 0xC0U) != 0x80U || (field.tag & 0x20U) == 0) {
        throw SpnegoParseError(SpnegoErrorCode::InvalidExplicitWrapper,
                               "SPNEGO context field must use constructed explicit tagging",
                               field.offset);
    }
    const unsigned int tag_number = static_cast<unsigned int>(field.tag & 0x1FU);
    if (tag_number > 3U) {
        throw SpnegoParseError(SpnegoErrorCode::InvalidTag,
                               "unexpected SPNEGO context tag number", field.offset);
    }
    if (seen_tags[tag_number]) {
        throw SpnegoParseError(SpnegoErrorCode::DuplicateContextTag,
                               "duplicate SPNEGO context tag", field.offset);
    }
    if (static_cast<int>(tag_number) < last_tag) {
        throw SpnegoParseError(SpnegoErrorCode::ContextTagOrder,
                               "SPNEGO context tags are not in canonical field order",
                               field.offset);
    }
    seen_tags[tag_number] = true;
    last_tag = static_cast<int>(tag_number);
}

TlvView readSingleInnerTlv(const TlvView& field, const Bytes& wire,
                           SpnegoErrorCode expected_error) {
    DerCursor wrapper(wire, field.content_offset, field.end);
    TlvView inner = wrapper.readTlv();
    wrapper.expectEnd(expected_error);
    return inner;
}

NegTokenInit parseInitSequence(const TlvView& sequence, const Bytes& wire) {
    NegTokenInit init;
    DerCursor cursor(wire, sequence.content_offset, sequence.end);
    bool seen_tags[4] = {false, false, false, false};
    int last_tag = -1;
    bool has_mech_types = false;

    while (!cursor.eof()) {
        TlvView field = cursor.readTlv();
        validateContextFieldTag(field, seen_tags, last_tag);
        const unsigned int tag_number = static_cast<unsigned int>(field.tag & 0x1FU);
        TlvView inner = readSingleInnerTlv(field, wire, SpnegoErrorCode::InvalidExplicitWrapper);

        if (tag_number == 0) {
            if (inner.tag != kDerTagSequence) {
                throw SpnegoParseError(SpnegoErrorCode::InvalidExplicitWrapper,
                                       "[0] mechTypes must wrap a SEQUENCE OF OID",
                                       inner.offset);
            }
            DerCursor list_cursor(wire, inner.content_offset, inner.end);
            while (!list_cursor.eof()) {
                TlvView oid_tlv = list_cursor.readTlv();
                init.mech_types.push_back(decodeOidTlv(oid_tlv, wire));
            }
            list_cursor.expectEnd(SpnegoErrorCode::TrailingBytes);

            if (init.mech_types.empty()) {
                throw SpnegoParseError(SpnegoErrorCode::EmptyMechTypes,
                                       "NegTokenInit.mechTypes must not be empty", inner.offset);
            }
            if (oidListHasDuplicates(init.mech_types)) {
                throw SpnegoParseError(SpnegoErrorCode::DuplicateOid,
                                       "NegTokenInit.mechTypes contains a duplicate OID",
                                       inner.offset);
            }
            init.mech_types_tlv.assign(
                wire.begin() + static_cast<std::ptrdiff_t>(inner.offset),
                wire.begin() + static_cast<std::ptrdiff_t>(inner.end));
            has_mech_types = true;
        } else if (tag_number == 1) {
            if (inner.tag != kDerTagBitString) {
                throw SpnegoParseError(SpnegoErrorCode::InvalidExplicitWrapper,
                                       "[1] reqFlags must wrap a BIT STRING", inner.offset);
            }
            if (inner.length == 0) {
                throw SpnegoParseError(SpnegoErrorCode::InvalidTag,
                                       "reqFlags BIT STRING is empty", inner.content_offset);
            }
            const std::uint8_t unused_bits = wire[inner.content_offset];
            if (unused_bits > 7U) {
                throw SpnegoParseError(SpnegoErrorCode::InvalidTag,
                                       "reqFlags BIT STRING has invalid unused-bit count",
                                       inner.content_offset);
            }
            init.req_flags_bit_string.emplace(
                wire.begin() + static_cast<std::ptrdiff_t>(inner.content_offset),
                wire.begin() + static_cast<std::ptrdiff_t>(inner.end));
        } else if (tag_number == 2) {
            if (inner.tag != kDerTagOctetString) {
                throw SpnegoParseError(SpnegoErrorCode::InvalidExplicitWrapper,
                                       "[2] mechToken must wrap an OCTET STRING", inner.offset);
            }
            init.mech_token.emplace(wire.begin() +
                                       static_cast<std::ptrdiff_t>(inner.content_offset),
                                   wire.begin() + static_cast<std::ptrdiff_t>(inner.end));
        } else if (tag_number == 3) {
            if (inner.tag != kDerTagOctetString) {
                throw SpnegoParseError(SpnegoErrorCode::InvalidExplicitWrapper,
                                       "[3] mechListMIC must wrap an OCTET STRING", inner.offset);
            }
            init.mech_list_mic.emplace(
                wire.begin() + static_cast<std::ptrdiff_t>(inner.content_offset),
                wire.begin() + static_cast<std::ptrdiff_t>(inner.end));
        }
    }
    cursor.expectEnd(SpnegoErrorCode::TrailingBytes);

    if (!has_mech_types) {
        throw SpnegoParseError(SpnegoErrorCode::MissingRequiredField,
                               "NegTokenInit requires [0] mechTypes", sequence.offset);
    }
    return init;
}

NegTokenResp parseResponseSequence(const TlvView& sequence, const Bytes& wire) {
    NegTokenResp response;
    DerCursor cursor(wire, sequence.content_offset, sequence.end);
    bool seen_tags[4] = {false, false, false, false};
    int last_tag = -1;

    while (!cursor.eof()) {
        TlvView field = cursor.readTlv();
        validateContextFieldTag(field, seen_tags, last_tag);
        const unsigned int tag_number = static_cast<unsigned int>(field.tag & 0x1FU);
        TlvView inner = readSingleInnerTlv(field, wire, SpnegoErrorCode::InvalidExplicitWrapper);

        if (tag_number == 0) {
            if (inner.tag != kDerTagEnumerated || inner.length != 1) {
                throw SpnegoParseError(SpnegoErrorCode::InvalidEnumeratedValue,
                                       "negState must be a one-byte ENUMERATED", inner.offset);
            }
            const std::uint8_t value = wire[inner.content_offset];
            if (value > static_cast<std::uint8_t>(NegState::RequestMic)) {
                throw SpnegoParseError(SpnegoErrorCode::InvalidEnumeratedValue,
                                       "unknown SPNEGO negState value", inner.content_offset);
            }
            response.neg_state = static_cast<NegState>(value);
        } else if (tag_number == 1) {
            response.supported_mech = decodeOidTlv(inner, wire);
        } else if (tag_number == 2) {
            if (inner.tag != kDerTagOctetString) {
                throw SpnegoParseError(SpnegoErrorCode::InvalidExplicitWrapper,
                                       "[2] responseToken must wrap an OCTET STRING",
                                       inner.offset);
            }
            response.response_token.emplace(
                wire.begin() + static_cast<std::ptrdiff_t>(inner.content_offset),
                wire.begin() + static_cast<std::ptrdiff_t>(inner.end));
        } else if (tag_number == 3) {
            if (inner.tag != kDerTagOctetString) {
                throw SpnegoParseError(SpnegoErrorCode::InvalidExplicitWrapper,
                                       "[3] mechListMIC must wrap an OCTET STRING",
                                       inner.offset);
            }
            response.mech_list_mic.emplace(
                wire.begin() + static_cast<std::ptrdiff_t>(inner.content_offset),
                wire.begin() + static_cast<std::ptrdiff_t>(inner.end));
        }
    }
    cursor.expectEnd(SpnegoErrorCode::TrailingBytes);
    return response;
}

} // namespace

Oid makeOid(const std::string& dotted) {
    if (dotted.empty()) {
        throw SpnegoParseError(SpnegoErrorCode::InvalidOidEncoding, "OID dotted string is empty");
    }

    std::vector<std::uint64_t> arcs;
    std::size_t start = 0;
    while (start <= dotted.size()) {
        const std::size_t dot = dotted.find('.', start);
        const std::string part = dotted.substr(start, dot == std::string::npos ? std::string::npos
                                                                               : dot - start);
        if (part.empty() || !std::all_of(part.begin(), part.end(),
                                         [](char ch) { return ch >= '0' && ch <= '9'; })) {
            throw SpnegoParseError(SpnegoErrorCode::InvalidOidEncoding,
                                   "OID dotted component is not a decimal integer");
        }

        std::uint64_t value = 0;
        for (char ch : part) {
            const std::uint64_t digit = static_cast<std::uint64_t>(ch - '0');
            if (value > (std::numeric_limits<std::uint64_t>::max() - digit) / 10U) {
                throw SpnegoParseError(SpnegoErrorCode::InvalidOidEncoding,
                                       "OID component overflows uint64");
            }
            value = value * 10U + digit;
        }
        arcs.push_back(value);

        if (dot == std::string::npos) {
            break;
        }
        start = dot + 1;
    }

    if (arcs.size() < 2 || arcs[0] > 2U) {
        throw SpnegoParseError(SpnegoErrorCode::InvalidOidEncoding,
                               "OID must have at least two valid initial arcs");
    }

    const std::uint64_t first_combined = arcs[0] * 40U + arcs[1];
    Bytes content = encodeBase128(first_combined);
    for (std::size_t index = 2; index < arcs.size(); ++index) {
        Bytes subidentifier = encodeBase128(arcs[index]);
        content.insert(content.end(), subidentifier.begin(), subidentifier.end());
    }

    Oid oid;
    oid.dotted = dotted;
    oid.content = std::move(content);
    oid.tlv = encodeDerTlv(kDerTagOid, oid.content);
    return oid;
}

std::string oidToDotted(const Bytes& content) {
    if (content.empty()) {
        throw SpnegoParseError(SpnegoErrorCode::InvalidOidEncoding, "OID content is empty");
    }
    DerCursor cursor(content, 0, content.size());
    const std::uint64_t first_combined = readBase128Subidentifier(cursor, 0);
    std::vector<std::uint64_t> arcs;
    if (first_combined < 40U) {
        arcs.push_back(0);
        arcs.push_back(first_combined);
    } else if (first_combined < 80U) {
        arcs.push_back(1);
        arcs.push_back(first_combined - 40U);
    } else {
        arcs.push_back(2);
        arcs.push_back(first_combined - 80U);
    }
    while (!cursor.eof()) {
        arcs.push_back(readBase128Subidentifier(cursor, cursor.position()));
    }

    std::string dotted;
    for (std::size_t index = 0; index < arcs.size(); ++index) {
        if (index != 0) {
            dotted.push_back('.');
        }
        dotted += std::to_string(arcs[index]);
    }
    return dotted;
}

Bytes encodeDerLength(std::size_t length) {
    Bytes encoded;
    if (length < 128U) {
        encoded.push_back(static_cast<std::uint8_t>(length));
        return encoded;
    }

    std::array<std::uint8_t, sizeof(std::size_t)> octets{};
    unsigned int count = 0;
    std::size_t value = length;
    while (value != 0) {
        octets[count++] = static_cast<std::uint8_t>(value & 0xFFU);
        value >>= 8U;
    }
    encoded.push_back(static_cast<std::uint8_t>(0x80U | count));
    for (unsigned int index = count; index > 0; --index) {
        encoded.push_back(octets[index - 1]);
    }
    return encoded;
}

Bytes encodeDerTlv(std::uint8_t tag, const Bytes& content) {
    Bytes encoded;
    encoded.push_back(tag);
    Bytes length = encodeDerLength(content.size());
    encoded.insert(encoded.end(), length.begin(), length.end());
    encoded.insert(encoded.end(), content.begin(), content.end());
    return encoded;
}

Bytes encodeOidTlv(const Oid& oid) {
    if (!oid.tlv.empty()) {
        return oid.tlv;
    }
    return encodeDerTlv(kDerTagOid, oid.content);
}

Bytes encodeMechTypeListTlv(const std::vector<Oid>& mechanisms) {
    Bytes content;
    for (const Oid& mechanism : mechanisms) {
        Bytes oid_tlv = encodeOidTlv(mechanism);
        content.insert(content.end(), oid_tlv.begin(), oid_tlv.end());
    }
    return encodeDerTlv(kDerTagSequence, content);
}

Bytes encodeNegTokenInitWire(const std::vector<Oid>& mechanisms,
                             const std::optional<Bytes>& mech_token,
                             const std::optional<Bytes>& mech_list_mic,
                             const std::optional<Bytes>& req_flags_bit_string,
                             bool wrap_gss_api) {
    if (mechanisms.empty()) {
        throw SpnegoParseError(SpnegoErrorCode::EmptyMechTypes,
                               "cannot encode NegTokenInit without mechTypes");
    }
    if (oidListHasDuplicates(mechanisms)) {
        throw SpnegoParseError(SpnegoErrorCode::DuplicateOid,
                               "cannot encode NegTokenInit with duplicate OIDs");
    }

    Bytes sequence_content = encodeContextExplicit(0, encodeMechTypeListTlv(mechanisms));
    if (req_flags_bit_string.has_value()) {
        appendBytes(sequence_content, encodeContextExplicit(
            1, encodeDerTlv(kDerTagBitString, *req_flags_bit_string)));
    }
    if (mech_token.has_value()) {
        appendBytes(sequence_content,
                    encodeContextExplicit(2, encodeOctetString(*mech_token)));
    }
    if (mech_list_mic.has_value()) {
        appendBytes(sequence_content,
                    encodeContextExplicit(3, encodeOctetString(*mech_list_mic)));
    }

    Bytes init_sequence = encodeDerTlv(kDerTagSequence, sequence_content);
    if (!wrap_gss_api) {
        return init_sequence;
    }

    Bytes gss_content = makeOid(kSpnegoOidDotted).tlv;
    appendBytes(gss_content, encodeContextExplicit(0, init_sequence));
    return encodeDerTlv(kDerTagApplication0, gss_content);
}

Bytes encodeNegTokenRespWire(const std::optional<NegState>& neg_state,
                             const std::optional<Oid>& supported_mech,
                             const std::optional<Bytes>& response_token,
                             const std::optional<Bytes>& mech_list_mic) {
    Bytes sequence_content;
    if (neg_state.has_value()) {
        appendBytes(sequence_content, encodeContextExplicit(0, encodeEnumerated(*neg_state)));
    }
    if (supported_mech.has_value()) {
        appendBytes(sequence_content,
                    encodeContextExplicit(1, encodeOidTlv(*supported_mech)));
    }
    if (response_token.has_value()) {
        appendBytes(sequence_content,
                    encodeContextExplicit(2, encodeOctetString(*response_token)));
    }
    if (mech_list_mic.has_value()) {
        appendBytes(sequence_content,
                    encodeContextExplicit(3, encodeOctetString(*mech_list_mic)));
    }

    Bytes response_sequence = encodeDerTlv(kDerTagSequence, sequence_content);
    return encodeDerTlv(kDerContext1, response_sequence);
}

ParsedToken parseSpnegoToken(const Bytes& wire) {
    if (wire.empty()) {
        throw SpnegoParseError(SpnegoErrorCode::InvalidWireSize, "SPNEGO token is empty");
    }

    DerCursor root(wire, 0, wire.size());
    TlvView top = root.readTlv();
    root.expectEnd();

    ParsedToken parsed;
    if (top.tag == kDerTagApplication0) {
        DerCursor gss(wire, top.content_offset, top.end);
        TlvView mechanism_oid_tlv = gss.readTlv();
        Oid mechanism_oid = decodeOidTlv(mechanism_oid_tlv, wire);
        if (mechanism_oid.dotted != kSpnegoOidDotted) {
            throw SpnegoParseError(SpnegoErrorCode::MissingSpnegoOid,
                                   "GSS-API wrapper does not identify SPNEGO",
                                   mechanism_oid_tlv.offset);
        }
        if (gss.eof()) {
            throw SpnegoParseError(SpnegoErrorCode::InvalidGssWrapper,
                                   "GSS-API wrapper is missing NegTokenInit", top.end);
        }

        TlvView init_choice = gss.readTlv();
        if (init_choice.tag != kDerContext0) {
            throw SpnegoParseError(SpnegoErrorCode::InvalidTopLevelTag,
                                   "initial SPNEGO token must use [0] NegTokenInit",
                                   init_choice.offset);
        }
        gss.expectEnd(SpnegoErrorCode::TrailingBytes);

        DerCursor choice(wire, init_choice.content_offset, init_choice.end);
        TlvView init_sequence = choice.readTlv();
        if (init_sequence.tag != kDerTagSequence) {
            throw SpnegoParseError(SpnegoErrorCode::InvalidExplicitWrapper,
                                   "[0] NegTokenInit must contain a SEQUENCE",
                                   init_sequence.offset);
        }
        choice.expectEnd(SpnegoErrorCode::InvalidExplicitWrapper);

        parsed.kind = ParsedToken::Kind::Init;
        parsed.init = parseInitSequence(init_sequence, wire);
        parsed.init.wire = wire;
        return parsed;
    }

    if (top.tag == kDerContext1) {
        DerCursor response_choice(wire, top.content_offset, top.end);
        TlvView response_sequence = response_choice.readTlv();
        if (response_sequence.tag != kDerTagSequence) {
            throw SpnegoParseError(SpnegoErrorCode::InvalidExplicitWrapper,
                                   "[1] NegTokenResp must contain a SEQUENCE",
                                   response_sequence.offset);
        }
        response_choice.expectEnd(SpnegoErrorCode::InvalidExplicitWrapper);

        parsed.kind = ParsedToken::Kind::Response;
        parsed.response = parseResponseSequence(response_sequence, wire);
        parsed.response.wire = wire;
        return parsed;
    }

    throw SpnegoParseError(SpnegoErrorCode::InvalidTopLevelTag,
                           "SPNEGO token must start with 0x60 NegTokenInit or 0xA1 NegTokenResp",
                           top.offset);
}

ParseResult tryParseSpnegoToken(const Bytes& wire) {
    try {
        ParsedToken token = parseSpnegoToken(wire);
        return ParseResult{true, std::move(token), Diagnostic{}};
    } catch (const SpnegoParseError& error) {
        ParseResult result;
        result.ok = false;
        result.diagnostic = Diagnostic{"DER parsing", error.code, error.what(), error.offset};
        return result;
    } catch (const std::exception& error) {
        ParseResult result;
        result.ok = false;
        result.diagnostic = Diagnostic{"DER parsing", SpnegoErrorCode::InvalidDerLength,
                                        error.what(), 0};
        return result;
    }
}

void MechanismRegistry::registerMechanism(MechanismBinding binding) {
    mechanisms_.emplace(binding.oid.dotted, std::move(binding));
}

const MechanismBinding* MechanismRegistry::find(const Oid& oid) const {
    auto iterator = mechanisms_.find(oid.dotted);
    return iterator == mechanisms_.end() ? nullptr : &iterator->second;
}

bool MechanismRegistry::contains(const Oid& oid) const {
    return mechanisms_.find(oid.dotted) != mechanisms_.end();
}

std::vector<Oid> MechanismRegistry::oids() const {
    std::vector<Oid> result;
    result.reserve(mechanisms_.size());
    for (const auto& entry : mechanisms_) {
        result.push_back(entry.second.oid);
    }
    return result;
}

bool oidListContains(const std::vector<Oid>& mechanisms, const Oid& oid) {
    return std::any_of(mechanisms.begin(), mechanisms.end(),
                       [&oid](const Oid& candidate) { return candidate == oid; });
}

bool oidListHasDuplicates(const std::vector<Oid>& mechanisms) {
    for (std::size_t index = 0; index < mechanisms.size(); ++index) {
        for (std::size_t other = index + 1; other < mechanisms.size(); ++other) {
            if (mechanisms[index] == mechanisms[other]) {
                return true;
            }
        }
    }
    return false;
}

} // namespace spnego
