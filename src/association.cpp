#include "dlms/auth/association.hpp"

#include <algorithm>

namespace dlms {
namespace auth {

namespace {

Result<BerElement> parse_single_child(const Bytes& content, std::uint8_t expected_tag,
                                      const char* description) {
    auto parsed = parse_ber_element(content);
    if (!parsed) {
        return parsed;
    }
    if (parsed->total_length != content.size() || parsed->tag != expected_tag) {
        return Result<BerElement>::failure(
            ErrorCode::MalformedAssociation,
            std::string(description) + " has an invalid BER wrapper");
    }
    return parsed;
}

Result<Oid> parse_explicit_oid(const Bytes& content, const char* description) {
    auto oid_element = parse_single_child(content, 0x06, description);
    if (!oid_element) {
        return Result<Oid>::failure(oid_element.status.code, oid_element.status.message);
    }
    return decode_oid_content(oid_element->value);
}

Result<Oid> parse_mechanism_field(const BerElement& field) {
    if (field.tag == 0x8B) {
        return decode_oid_content(field.value);
    }
    if (field.tag == 0xAB) {
        auto oid_element = parse_single_child(field.value, 0x06, "mechanism-name");
        if (!oid_element) {
            return Result<Oid>::failure(oid_element.status.code,
                                        oid_element.status.message);
        }
        return decode_oid_content(oid_element->value);
    }
    return Result<Oid>::failure(
        ErrorCode::MalformedAssociation, "Unsupported mechanism-name BER tag");
}

Result<SystemTitle> parse_ap_title(const Bytes& content, const char* description) {
    if (content.size() == 8) {
        return system_title_from_bytes(content);
    }

    auto children = parse_ber_children(content);
    if (!children) {
        return Result<SystemTitle>::failure(children.status.code, children.status.message);
    }
    bool found = false;
    SystemTitle title;
    for (const BerElement& child : children.value) {
        if (child.tag != 0x04 && child.tag != 0x80) {
            continue;
        }
        if (found) {
            return Result<SystemTitle>::failure(
                ErrorCode::MalformedAssociation,
                std::string(description) + " contains multiple title octet strings");
        }
        auto parsed_title = system_title_from_bytes(child.value);
        if (!parsed_title) {
            return Result<SystemTitle>::failure(
                ErrorCode::BadSystemTitle,
                std::string(description) + " must be exactly 8 bytes");
        }
        title = parsed_title.value;
        found = true;
    }
    if (!found) {
        return Result<SystemTitle>::failure(
            ErrorCode::BadSystemTitle,
            std::string(description) + " is missing the System Title");
    }
    return Result<SystemTitle>::success(title);
}

Result<Bytes> parse_authentication_value(const Bytes& content, const char* description) {
    if (!content.empty() && content[0] != 0x80 && content[0] != 0x04 &&
        content.size() >= 8 && content.size() <= 64) {
        return Result<Bytes>::success(content);
    }

    auto children = parse_ber_children(content);
    if (!children) {
        if (content.size() >= 8 && content.size() <= 64) {
            return Result<Bytes>::success(content);
        }
        return Result<Bytes>::failure(children.status.code, children.status.message);
    }
    if (children->size() != 1) {
        return Result<Bytes>::failure(
            ErrorCode::MalformedAssociation,
            std::string(description) + " must contain exactly one value");
    }
    const BerElement& value = children->front();
    if (value.tag != 0x80 && value.tag != 0x04) {
        return Result<Bytes>::failure(
            ErrorCode::MalformedAssociation,
            std::string(description) + " uses an unsupported authentication value encoding");
    }
    return Result<Bytes>::success(value.value);
}

bool challenge_size_valid(std::size_t size, const AssociationPolicy& policy) {
    return size >= policy.minimum_challenge_length &&
           size <= policy.maximum_challenge_length;
}

Result<std::uint8_t> parse_integer_value(const BerElement& element) {
    Bytes integer_value = element.value;
    if (integer_value.size() >= 3 && integer_value[0] == 0x02) {
        auto inner = parse_single_child(integer_value, 0x02, "ASN.1 INTEGER");
        if (!inner) {
            return Result<std::uint8_t>::failure(inner.status.code, inner.status.message);
        }
        integer_value = inner->value;
    }
    if (integer_value.empty()) {
        return Result<std::uint8_t>::failure(
            ErrorCode::MalformedAssociation, "Empty ASN.1 INTEGER");
    }
    if (integer_value.size() > 2) {
        return Result<std::uint8_t>::failure(
            ErrorCode::MalformedAssociation, "ASN.1 INTEGER is too large");
    }
    std::uint32_t value = 0;
    for (std::uint8_t byte : integer_value) {
        value = (value << 8) | byte;
    }
    if (value > 255) {
        return Result<std::uint8_t>::failure(
            ErrorCode::MalformedAssociation, "ASN.1 INTEGER does not fit in one octet");
    }
    return Result<std::uint8_t>::success(static_cast<std::uint8_t>(value));
}

Result<std::uint8_t> find_diagnostic_integer(const Bytes& content) {
    auto children = parse_ber_children(content);
    if (!children) {
        return Result<std::uint8_t>::failure(children.status.code, children.status.message);
    }
    std::optional<std::uint8_t> result;
    for (const BerElement& child : children.value) {
        if (child.tag == 0x02) {
            auto parsed = parse_integer_value(child);
            if (!parsed) {
                return parsed;
            }
            result = parsed.value;
            continue;
        }
        auto nested = find_diagnostic_integer(child.value);
        if (nested) {
            result = nested.value;
        }
    }
    if (!result) {
        return Result<std::uint8_t>::failure(
            ErrorCode::MalformedAssociation,
            "AARE source diagnostic does not contain an integer");
    }
    return Result<std::uint8_t>::success(*result);
}

Bytes encode_integer(std::uint8_t value) {
    if (value >= 0x80) {
        return Bytes{0x00, value};
    }
    return Bytes{value};
}

Bytes encode_aare_diagnostic(std::uint8_t value) {
    return encode_tlv(0xA1, encode_tlv(0x02, encode_integer(value)));
}

Status enforce_context(const Oid& actual, const AssociationPolicy& policy,
                       bool ciphering_context) {
    if (actual != policy.expected_application_context) {
        if (policy.require_ciphering_context && ciphering_context &&
            actual == ln_referencing_oid()) {
            return Status::failure(
                ErrorCode::PlaintextContextDowngrade,
                "AARQ/AARE requested plaintext LN context instead of LN with ciphering");
        }
        return Status::failure(
            ErrorCode::WrongApplicationContext,
            "Unexpected DLMS/COSEM Application Context Name");
    }
    return Status::success();
}

}  // namespace

bool challenge_length_is_valid(const Bytes& challenge, const AssociationPolicy& policy) {
    return challenge_size_valid(challenge.size(), policy);
}

Result<Aarq> parse_aarq(const Bytes& input, const AssociationPolicy& policy) {
    auto outer = parse_ber_element(input);
    if (!outer) {
        return Result<Aarq>::failure(outer.status.code, outer.status.message);
    }
    if (outer->tag != aarq_tag) {
        return Result<Aarq>::failure(
            ErrorCode::MalformedAssociation, "Expected AARQ tag 0x60");
    }
    if (outer->total_length != input.size()) {
        return Result<Aarq>::failure(
            ErrorCode::MalformedAssociation, "AARQ has trailing bytes");
    }

    auto fields = parse_ber_children(outer->value);
    if (!fields) {
        return Result<Aarq>::failure(fields.status.code, fields.status.message);
    }

    bool have_context = false;
    bool have_mechanism = false;
    bool have_calling_title = false;
    bool have_called_title = false;
    bool have_challenge = false;
    Aarq aarq;

    for (const BerElement& field : fields.value) {
        if (field.tag == 0xA1) {
            if (have_context) {
                return Result<Aarq>::failure(
                    ErrorCode::DuplicateField, "Duplicate AARQ application-context-name");
            }
            auto parsed = parse_explicit_oid(field.value, "application-context-name");
            if (!parsed) {
                return Result<Aarq>::failure(parsed.status.code, parsed.status.message);
            }
            aarq.application_context = parsed.value;
            have_context = true;
        } else if (field.tag == 0x8B || field.tag == 0xAB) {
            if (have_mechanism) {
                return Result<Aarq>::failure(
                    ErrorCode::DuplicateField, "Duplicate AARQ mechanism-name");
            }
            auto parsed = parse_mechanism_field(field);
            if (!parsed) {
                return Result<Aarq>::failure(parsed.status.code, parsed.status.message);
            }
            aarq.mechanism_name = parsed.value;
            have_mechanism = true;
        } else if (field.tag == 0xA6 || field.tag == 0x86) {
            if (have_calling_title) {
                return Result<Aarq>::failure(
                    ErrorCode::DuplicateField, "Duplicate AARQ calling-AP-title");
            }
            auto parsed =
                field.tag == 0x86 ? system_title_from_bytes(field.value)
                                  : parse_ap_title(field.value, "calling-AP-title");
            if (!parsed) {
                return Result<Aarq>::failure(parsed.status.code, parsed.status.message);
            }
            aarq.sender_system_title = parsed.value;
            have_calling_title = true;
        } else if (field.tag == 0xA2 || field.tag == 0xA4 || field.tag == 0x82 ||
                   field.tag == 0x84) {
            auto parsed =
                (field.tag == 0x82 || field.tag == 0x84)
                    ? system_title_from_bytes(field.value)
                    : parse_ap_title(field.value, "called-AP-title");
            if (parsed) {
                if (have_called_title) {
                    return Result<Aarq>::failure(
                        ErrorCode::DuplicateField, "Duplicate AARQ called/responding AP-title");
                }
                aarq.receiver_system_title = parsed.value;
                have_called_title = true;
            }
        } else if (field.tag == 0xAC || field.tag == 0x8C) {
            if (have_challenge) {
                return Result<Aarq>::failure(
                    ErrorCode::DuplicateField, "Duplicate AARQ calling-authentication-value");
            }
            auto parsed =
                field.tag == 0x8C
                    ? Result<Bytes>::success(field.value)
                    : parse_authentication_value(field.value,
                                                 "calling-authentication-value");
            if (!parsed) {
                return Result<Aarq>::failure(parsed.status.code, parsed.status.message);
            }
            aarq.cto_s = parsed.value;
            have_challenge = true;
        }
    }

    if (!have_context) {
        return Result<Aarq>::failure(
            ErrorCode::MalformedAssociation, "AARQ is missing application-context-name");
    }
    if (!have_mechanism) {
        return Result<Aarq>::failure(
            ErrorCode::MalformedAssociation, "AARQ is missing mechanism-name");
    }
    if (!have_calling_title) {
        return Result<Aarq>::failure(
            ErrorCode::BadSystemTitle, "AARQ is missing an 8-byte calling System Title");
    }
    if (!have_challenge) {
        return Result<Aarq>::failure(
            ErrorCode::MalformedAssociation, "AARQ is missing CtoS");
    }

    Status context_status = enforce_context(aarq.application_context, policy, true);
    if (!context_status) {
        return Result<Aarq>(context_status);
    }
    if (aarq.mechanism_name != policy.expected_mechanism) {
        return Result<Aarq>::failure(
            ErrorCode::WrongMechanism,
            "AARQ mechanism-name is not HLS-GMAC (Mechanism 5)");
    }
    if (!challenge_size_valid(aarq.cto_s.size(), policy)) {
        if (aarq.cto_s.size() < policy.minimum_challenge_length) {
            return Result<Aarq>::failure(
                ErrorCode::ChallengeTooShort, "CtoS is shorter than 8 bytes");
        }
        return Result<Aarq>::failure(
            ErrorCode::ChallengeTooLong, "CtoS is longer than 64 bytes");
    }
    return Result<Aarq>::success(std::move(aarq));
}

Result<Aarq> parse_aarq(const Bytes& input) {
    return parse_aarq(input, AssociationPolicy{});
}

Result<Aare> parse_aare(const Bytes& input, const AssociationPolicy& policy) {
    auto outer = parse_ber_element(input);
    if (!outer) {
        return Result<Aare>::failure(outer.status.code, outer.status.message);
    }
    if (outer->tag != aare_tag) {
        return Result<Aare>::failure(
            ErrorCode::MalformedAssociation, "Expected AARE tag 0x61");
    }
    if (outer->total_length != input.size()) {
        return Result<Aare>::failure(
            ErrorCode::MalformedAssociation, "AARE has trailing bytes");
    }

    auto fields = parse_ber_children(outer->value);
    if (!fields) {
        return Result<Aare>::failure(fields.status.code, fields.status.message);
    }

    bool have_context = false;
    bool have_mechanism = false;
    bool have_responding_title = false;
    bool have_receiver_title = false;
    bool have_challenge = false;
    bool have_result = false;
    bool have_diagnostic = false;
    Aare aare;

    for (const BerElement& field : fields.value) {
        if (field.tag == 0xA1) {
            if (have_context) {
                return Result<Aare>::failure(
                    ErrorCode::DuplicateField, "Duplicate AARE application-context-name");
            }
            auto parsed = parse_explicit_oid(field.value, "application-context-name");
            if (!parsed) {
                return Result<Aare>::failure(parsed.status.code, parsed.status.message);
            }
            aare.application_context = parsed.value;
            have_context = true;
        } else if (field.tag == 0x8B || field.tag == 0xAB) {
            if (have_mechanism) {
                return Result<Aare>::failure(
                    ErrorCode::DuplicateField, "Duplicate AARE mechanism-name");
            }
            auto parsed = parse_mechanism_field(field);
            if (!parsed) {
                return Result<Aare>::failure(parsed.status.code, parsed.status.message);
            }
            aare.mechanism_name = parsed.value;
            have_mechanism = true;
        } else if (field.tag == 0xA4 || field.tag == 0x84) {
            if (have_responding_title) {
                return Result<Aare>::failure(
                    ErrorCode::DuplicateField, "Duplicate AARE responding AP-title");
            }
            auto parsed =
                field.tag == 0x84
                    ? system_title_from_bytes(field.value)
                    : parse_ap_title(field.value, "responding-AP-title");
            if (!parsed) {
                return Result<Aare>::failure(parsed.status.code, parsed.status.message);
            }
            aare.sender_system_title = parsed.value;
            have_responding_title = true;
        } else if (field.tag == 0xA6 || field.tag == 0x86) {
            auto parsed =
                field.tag == 0x86
                    ? system_title_from_bytes(field.value)
                    : parse_ap_title(field.value, "AARE receiver AP-title");
            if (parsed) {
                if (!have_responding_title) {
                    aare.sender_system_title = parsed.value;
                    have_responding_title = true;
                } else {
                    if (have_receiver_title) {
                        return Result<Aare>::failure(
                            ErrorCode::DuplicateField, "Duplicate AARE receiver AP-title");
                    }
                    aare.receiver_system_title = parsed.value;
                    have_receiver_title = true;
                }
            }
        } else if (field.tag == 0xA2) {
            if (have_result) {
                return Result<Aare>::failure(
                    ErrorCode::DuplicateField, "Duplicate AARE result");
            }
            BerElement result_integer;
            result_integer.tag = 0xA2;
            result_integer.value = field.value;
            auto parsed = parse_integer_value(result_integer);
            if (!parsed) {
                return Result<Aare>::failure(parsed.status.code, parsed.status.message);
            }
            aare.association_result = parsed.value;
            have_result = true;
        } else if (field.tag == 0xA3) {
            if (have_diagnostic) {
                return Result<Aare>::failure(
                    ErrorCode::DuplicateField, "Duplicate AARE result-source-diagnostic");
            }
            auto parsed = find_diagnostic_integer(field.value);
            if (!parsed) {
                return Result<Aare>::failure(parsed.status.code, parsed.status.message);
            }
            aare.source_diagnostic = parsed.value;
            have_diagnostic = true;
        } else if (field.tag == 0xAD || field.tag == 0x8D) {
            if (have_challenge) {
                return Result<Aare>::failure(
                    ErrorCode::DuplicateField, "Duplicate AARE responding-authentication-value");
            }
            auto parsed =
                field.tag == 0x8D
                    ? Result<Bytes>::success(field.value)
                    : parse_authentication_value(field.value,
                                                 "responding-authentication-value");
            if (!parsed) {
                return Result<Aare>::failure(parsed.status.code, parsed.status.message);
            }
            aare.sto_c = parsed.value;
            have_challenge = true;
        }
    }

    if (!have_context) {
        return Result<Aare>::failure(
            ErrorCode::MalformedAssociation, "AARE is missing application-context-name");
    }
    if (!have_mechanism) {
        return Result<Aare>::failure(
            ErrorCode::MalformedAssociation, "AARE is missing mechanism-name");
    }
    if (!have_responding_title) {
        return Result<Aare>::failure(
            ErrorCode::BadSystemTitle, "AARE is missing an 8-byte responding System Title");
    }
    if (!have_challenge) {
        return Result<Aare>::failure(
            ErrorCode::MalformedAssociation, "AARE is missing StoC");
    }

    Status context_status = enforce_context(aare.application_context, policy, true);
    if (!context_status) {
        return Result<Aare>(context_status);
    }
    if (aare.mechanism_name != policy.expected_mechanism) {
        return Result<Aare>::failure(
            ErrorCode::WrongMechanism,
            "AARE mechanism-name is not HLS-GMAC (Mechanism 5)");
    }
    if (!challenge_size_valid(aare.sto_c.size(), policy)) {
        if (aare.sto_c.size() < policy.minimum_challenge_length) {
            return Result<Aare>::failure(
                ErrorCode::ChallengeTooShort, "StoC is shorter than 8 bytes");
        }
        return Result<Aare>::failure(
            ErrorCode::ChallengeTooLong, "StoC is longer than 64 bytes");
    }
    if (have_result && aare.association_result != 0) {
        return Result<Aare>::failure(
            ErrorCode::MalformedAssociation, "AARE did not accept the application association");
    }
    if (have_diagnostic && aare.source_diagnostic != 0x0E) {
        return Result<Aare>::failure(
            ErrorCode::AuthenticationRequired,
            "AARE does not require authentication (possible plaintext downgrade)");
    }
    return Result<Aare>::success(std::move(aare));
}

Result<Aare> parse_aare(const Bytes& input) {
    return parse_aare(input, AssociationPolicy{});
}

Bytes build_aarq(const Aarq& aarq) {
    Bytes content;
    Bytes context = encode_tlv(0x06, encode_oid_content(aarq.application_context));
    Bytes app_context = encode_tlv(0xA1, context);
    content.insert(content.end(), app_context.begin(), app_context.end());

    if (aarq.receiver_system_title) {
        Bytes receiver =
            encode_tlv(0xA2, encode_tlv(0x04, aarq.receiver_system_title->toBytes()));
        content.insert(content.end(), receiver.begin(), receiver.end());
    }

    Bytes title = encode_tlv(0xA6, encode_tlv(0x04, aarq.sender_system_title.toBytes()));
    content.insert(content.end(), title.begin(), title.end());

    Bytes acse = encode_tlv(0x8A, Bytes{0x07, 0x80});
    content.insert(content.end(), acse.begin(), acse.end());

    Bytes mechanism = encode_tlv(0x8B, encode_oid_content(aarq.mechanism_name));
    content.insert(content.end(), mechanism.begin(), mechanism.end());

    Bytes challenge = encode_tlv(0xAC, encode_tlv(0x80, aarq.cto_s));
    content.insert(content.end(), challenge.begin(), challenge.end());
    return encode_tlv(aarq_tag, content);
}

Bytes build_aare(const Aare& aare) {
    Bytes content;
    Bytes context = encode_tlv(0x06, encode_oid_content(aare.application_context));
    Bytes app_context = encode_tlv(0xA1, context);
    content.insert(content.end(), app_context.begin(), app_context.end());

    Bytes result = encode_tlv(0xA2, encode_tlv(0x02, encode_integer(aare.association_result)));
    content.insert(content.end(), result.begin(), result.end());

    Bytes diagnostic = encode_tlv(0xA3, encode_aare_diagnostic(aare.source_diagnostic));
    content.insert(content.end(), diagnostic.begin(), diagnostic.end());

    Bytes title = encode_tlv(0xA4, encode_tlv(0x04, aare.sender_system_title.toBytes()));
    content.insert(content.end(), title.begin(), title.end());

    if (aare.receiver_system_title) {
        Bytes receiver =
            encode_tlv(0xA6, encode_tlv(0x04, aare.receiver_system_title->toBytes()));
        content.insert(content.end(), receiver.begin(), receiver.end());
    }

    Bytes acse = encode_tlv(0x88, Bytes{0x07, 0x80});
    content.insert(content.end(), acse.begin(), acse.end());

    Bytes mechanism = encode_tlv(0x8B, encode_oid_content(aare.mechanism_name));
    content.insert(content.end(), mechanism.begin(), mechanism.end());

    Bytes challenge = encode_tlv(0xAD, encode_tlv(0x80, aare.sto_c));
    content.insert(content.end(), challenge.begin(), challenge.end());
    return encode_tlv(aare_tag, content);
}

}  // namespace auth
}  // namespace dlms
