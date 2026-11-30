#include "uefi/auth.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <limits>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace uefi {
namespace auth {
namespace {

constexpr std::uint8_t kTagInteger = 0x02U;
constexpr std::uint8_t kTagOctetString = 0x04U;
constexpr std::uint8_t kTagOid = 0x06U;
constexpr std::uint8_t kTagSequence = 0x30U;
constexpr std::uint8_t kTagSet = 0x31U;
constexpr std::uint8_t kTagContext0Constructed = 0xa0U;
constexpr std::uint8_t kTagContext0Primitive = 0x80U;
constexpr std::uint8_t kTagContext1Constructed = 0xa1U;
constexpr std::uint8_t kTagConstructedMask = 0x20U;
constexpr std::size_t kMaxDerDepth = 64U;

constexpr std::array<std::uint8_t, 9> kOidPkcs7SignedData{{
    0x2aU, 0x86U, 0x48U, 0x86U, 0xf7U, 0x0dU, 0x01U, 0x07U, 0x02U,
}};

constexpr std::array<std::uint8_t, 9> kOidPkcs7Data{{
    0x2aU, 0x86U, 0x48U, 0x86U, 0xf7U, 0x0dU, 0x01U, 0x07U, 0x01U,
}};

template <typename T>
Result<T> failure(ErrorCode code, std::string message) {
    Result<T> result;
    result.status.code = code;
    result.status.message = std::move(message);
    return result;
}

template <typename T>
Result<T> success(T value) {
    Result<T> result;
    result.value = std::move(value);
    return result;
}

Status status_ok() {
    return Status{};
}

Status status_failure(ErrorCode code, std::string message) {
    Status status;
    status.code = code;
    status.message = std::move(message);
    return status;
}

bool checked_add(std::size_t lhs, std::size_t rhs, std::size_t& result) noexcept {
    if (rhs > std::numeric_limits<std::size_t>::max() - lhs) {
        return false;
    }
    result = lhs + rhs;
    return true;
}

std::uint16_t read_u16(ByteView view, std::size_t offset) noexcept {
    const std::uint16_t low = static_cast<std::uint16_t>(view.bytes[offset]);
    const std::uint16_t high = static_cast<std::uint16_t>(view.bytes[offset + 1U]);
    return static_cast<std::uint16_t>(low | static_cast<std::uint16_t>(high << 8U));
}

std::uint32_t read_u32(ByteView view, std::size_t offset) noexcept {
    const std::uint32_t b0 = static_cast<std::uint32_t>(view.bytes[offset]);
    const std::uint32_t b1 = static_cast<std::uint32_t>(view.bytes[offset + 1U]);
    const std::uint32_t b2 = static_cast<std::uint32_t>(view.bytes[offset + 2U]);
    const std::uint32_t b3 = static_cast<std::uint32_t>(view.bytes[offset + 3U]);
    return b0 | (b1 << 8U) | (b2 << 16U) | (b3 << 24U);
}

Guid read_guid(ByteView view, std::size_t offset) noexcept {
    Guid guid;
    for (std::size_t index = 0; index < guid.bytes.size(); ++index) {
        guid.bytes[index] = view.bytes[offset + index];
    }
    return guid;
}

ByteView read_bytes(ByteView view, std::size_t offset, std::size_t length) noexcept {
    return view.subview(offset, length);
}

Bytes copy_bytes(ByteView view) {
    if (view.empty()) {
        return Bytes{};
    }
    return Bytes(view.bytes, view.bytes + view.size);
}

bool is_leap_year(std::uint16_t year) noexcept {
    return ((year % 4U) == 0U && (year % 100U) != 0U) || ((year % 400U) == 0U);
}

std::uint8_t days_in_month(std::uint16_t year, std::uint8_t month) noexcept {
    constexpr std::array<std::uint8_t, 12> kDays{{
        31U, 28U, 31U, 30U, 31U, 30U, 31U, 31U, 30U, 31U, 30U, 31U,
    }};
    if (month == 2U && is_leap_year(year)) {
        return 29U;
    }
    return kDays[static_cast<std::size_t>(month - 1U)];
}

struct TimePolicy {
    bool require_zero_subseconds = true;
    bool require_zero_timezone = true;
    bool require_zero_daylight = true;
    bool allow_unspecified_timezone = false;
};

Result<EfiTime> parse_efi_time_with_policy(ByteView input, const TimePolicy& policy) {
    if (input.size != 16U || input.bytes == nullptr) {
        return failure<EfiTime>(ErrorCode::Truncated, "EFI_TIME must be exactly 16 bytes");
    }

    EfiTime time;
    time.year = read_u16(input, 0U);
    time.month = input.bytes[2U];
    time.day = input.bytes[3U];
    time.hour = input.bytes[4U];
    time.minute = input.bytes[5U];
    time.second = input.bytes[6U];
    time.pad1 = input.bytes[7U];
    time.nanosecond = read_u32(input, 8U);
    const std::uint16_t timezone_bits = read_u16(input, 12U);
    time.timezone = static_cast<std::int16_t>(timezone_bits);
    time.daylight = input.bytes[14U];
    time.pad2 = input.bytes[15U];

    if (time.year < 1900U || time.year > 9999U) {
        return failure<EfiTime>(ErrorCode::InvalidTime, "EFI_TIME year must be in [1900, 9999]");
    }
    if (time.month < 1U || time.month > 12U) {
        return failure<EfiTime>(ErrorCode::InvalidTime, "EFI_TIME month must be in [1, 12]");
    }
    if (time.day < 1U || time.day > days_in_month(time.year, time.month)) {
        return failure<EfiTime>(ErrorCode::InvalidTime, "EFI_TIME day is not valid for the month");
    }
    if (time.hour > 23U || time.minute > 59U || time.second > 59U) {
        return failure<EfiTime>(ErrorCode::InvalidTime, "EFI_TIME clock field is out of range");
    }
    if (time.pad1 != 0U || time.pad2 != 0U) {
        return failure<EfiTime>(ErrorCode::NonCanonicalTime, "EFI_TIME Pad1/Pad2 must be zero");
    }
    if (policy.require_zero_subseconds && time.nanosecond != 0U) {
        return failure<EfiTime>(ErrorCode::NonCanonicalTime, "EFI_TIME Nanosecond must be zero");
    }
    if (!policy.require_zero_subseconds && time.nanosecond > 999999999U) {
        return failure<EfiTime>(ErrorCode::InvalidTime, "EFI_TIME Nanosecond is out of range");
    }

    const bool timezone_zero = timezone_bits == 0U;
    const bool timezone_unspecified = timezone_bits == 0xf801U;
    if (policy.require_zero_timezone && !timezone_zero) {
        return failure<EfiTime>(ErrorCode::NonCanonicalTime, "EFI_TIME TimeZone must be zero");
    }
    if (!policy.require_zero_timezone) {
        const bool valid_timezone = timezone_zero ||
                                    (policy.allow_unspecified_timezone && timezone_unspecified) ||
                                    (time.timezone >= -1440 && time.timezone <= 1440);
        if (!valid_timezone) {
            return failure<EfiTime>(ErrorCode::InvalidTime, "EFI_TIME TimeZone is out of range");
        }
    }
    if (time.daylight > 1U || (policy.require_zero_daylight && time.daylight != 0U)) {
        return failure<EfiTime>(ErrorCode::NonCanonicalTime, "EFI_TIME Daylight is invalid");
    }
    return success(time);
}

int compare_der_views(ByteView lhs, ByteView rhs) noexcept {
    const std::size_t common = std::min(lhs.size, rhs.size);
    for (std::size_t index = 0; index < common; ++index) {
        if (lhs.bytes[index] < rhs.bytes[index]) {
            return -1;
        }
        if (lhs.bytes[index] > rhs.bytes[index]) {
            return 1;
        }
    }
    if (lhs.size < rhs.size) {
        return -1;
    }
    if (lhs.size > rhs.size) {
        return 1;
    }
    return 0;
}

struct DerElement {
    std::uint8_t tag = 0;
    ByteView content;
    ByteView full;
};

Result<DerElement> read_der_element(ByteView input, std::size_t& offset) {
    if (offset > input.size || offset == input.size) {
        return failure<DerElement>(ErrorCode::Truncated, "missing DER element");
    }

    const std::size_t start = offset;
    const std::uint8_t tag = input.bytes[offset];
    ++offset;
    if (tag == 0U) {
        return failure<DerElement>(ErrorCode::InvalidDer, "DER end-of-contents marker is not allowed");
    }
    if ((tag & 0x1fU) == 0x1fU) {
        return failure<DerElement>(ErrorCode::InvalidDer, "high-tag-number DER is not supported");
    }
    if (offset >= input.size) {
        return failure<DerElement>(ErrorCode::Truncated, "missing DER length");
    }

    const std::uint8_t first_length = input.bytes[offset];
    ++offset;
    std::size_t length = 0;
    if ((first_length & 0x80U) == 0U) {
        length = static_cast<std::size_t>(first_length);
    } else {
        const std::uint8_t length_octets = static_cast<std::uint8_t>(first_length & 0x7fU);
        if (length_octets == 0U) {
            return failure<DerElement>(ErrorCode::IndefiniteLength, "BER indefinite length is forbidden");
        }
        if (static_cast<std::size_t>(length_octets) > sizeof(std::size_t)) {
            return failure<DerElement>(ErrorCode::InvalidLength, "DER length does not fit size_t");
        }
        if (static_cast<std::size_t>(length_octets) > input.size - offset) {
            return failure<DerElement>(ErrorCode::Truncated, "truncated DER length");
        }
        if (input.bytes[offset] == 0U) {
            return failure<DerElement>(ErrorCode::NonMinimalDer, "DER length has a leading zero");
        }
        for (std::size_t index = 0; index < static_cast<std::size_t>(length_octets); ++index) {
            const std::size_t next = input.bytes[offset + index];
            if (length > (std::numeric_limits<std::size_t>::max() - next) / 256U) {
                return failure<DerElement>(ErrorCode::InvalidLength, "DER length overflows size_t");
            }
            length = (length * 256U) + next;
        }
        offset += static_cast<std::size_t>(length_octets);
        if (length < 128U) {
            return failure<DerElement>(ErrorCode::NonMinimalDer, "long-form DER length used for a short value");
        }
    }

    if (length > input.size - offset) {
        return failure<DerElement>(ErrorCode::Truncated, "DER value extends past input");
    }
    const std::size_t header_size = offset - start;
    DerElement element;
    element.tag = tag;
    element.content = ByteView(input.bytes + offset, length);
    element.full = ByteView(input.bytes + start, header_size + length);
    offset += length;
    return success(element);
}

Result<std::vector<DerElement>> read_children(const DerElement& parent) {
    std::vector<DerElement> children;
    std::size_t offset = 0;
    while (offset < parent.content.size) {
        auto child = read_der_element(parent.content, offset);
        if (!child.ok()) {
            return failure<std::vector<DerElement>>(child.status.code, child.status.message);
        }
        children.push_back(child.value);
    }
    return success(std::move(children));
}

Status validate_der_tree(const DerElement& element, std::size_t depth);

Status validate_integer(const DerElement& element) {
    if (element.tag != kTagInteger) {
        return status_failure(ErrorCode::InvalidDer, "expected DER INTEGER");
    }
    if (element.content.empty()) {
        return status_failure(ErrorCode::InvalidDer, "DER INTEGER cannot be empty");
    }
    if (element.content.size > 1U) {
        const std::uint8_t first = element.content.bytes[0];
        const std::uint8_t second = element.content.bytes[1];
        if (first == 0U && (second & 0x80U) == 0U) {
            return status_failure(ErrorCode::NonMinimalDer, "DER INTEGER has a redundant leading zero");
        }
        if (first == 0xffU && (second & 0x80U) != 0U) {
            return status_failure(ErrorCode::NonMinimalDer, "DER INTEGER has a redundant leading 0xff");
        }
    }
    return status_ok();
}

Result<std::uint64_t> integer_to_u64(const DerElement& element) {
    const Status integer_status = validate_integer(element);
    if (!integer_status.ok()) {
        return failure<std::uint64_t>(integer_status.code, integer_status.message);
    }
    if ((element.content.bytes[0] & 0x80U) != 0U) {
        return failure<std::uint64_t>(ErrorCode::InvalidDer, "negative INTEGER is not allowed here");
    }
    std::size_t offset = 0;
    if (element.content.bytes[0] == 0U) {
        offset = 1U;
    }
    if (element.content.size - offset > 8U) {
        return failure<std::uint64_t>(ErrorCode::InvalidDer, "INTEGER is too large");
    }
    std::uint64_t value = 0;
    for (; offset < element.content.size; ++offset) {
        value = (value << 8U) | static_cast<std::uint64_t>(element.content.bytes[offset]);
    }
    return success(value);
}

Status validate_oid(const DerElement& element) {
    if (element.tag != kTagOid) {
        return status_failure(ErrorCode::InvalidDer, "expected OBJECT IDENTIFIER");
    }
    if (element.content.empty()) {
        return status_failure(ErrorCode::InvalidDer, "OBJECT IDENTIFIER cannot be empty");
    }

    std::size_t offset = 0;
    std::size_t subidentifier_count = 0;
    while (offset < element.content.size) {
        if (element.content.bytes[offset] == 0x80U) {
            return status_failure(ErrorCode::NonMinimalDer, "OBJECT IDENTIFIER has a redundant leading zero");
        }
        std::size_t groups = 0;
        bool terminated = false;
        while (offset < element.content.size) {
            const std::uint8_t value = element.content.bytes[offset];
            ++offset;
            ++groups;
            if (groups > 9U) {
                return status_failure(ErrorCode::InvalidDer, "OBJECT IDENTIFIER component is too large");
            }
            if ((value & 0x80U) == 0U) {
                terminated = true;
                break;
            }
        }
        if (!terminated) {
            return status_failure(ErrorCode::Truncated, "unterminated OBJECT IDENTIFIER component");
        }
        ++subidentifier_count;
    }
    if (subidentifier_count < 2U) {
        return status_failure(ErrorCode::InvalidDer, "OBJECT IDENTIFIER must contain at least two arcs");
    }
    return status_ok();
}

bool oid_equals(const DerElement& element, ByteView expected) noexcept {
    return element.content.size == expected.size &&
           compare_der_views(element.content, expected) == 0;
}

Status validate_algorithm_identifier(const DerElement& element) {
    if (element.tag != kTagSequence) {
        return status_failure(ErrorCode::InvalidDer, "AlgorithmIdentifier must be a SEQUENCE");
    }
    auto children = read_children(element);
    if (!children.ok()) {
        return children.status;
    }
    if (children.value.empty() || children.value.size() > 2U) {
        return status_failure(ErrorCode::InvalidDer, "AlgorithmIdentifier has an invalid field count");
    }
    const Status oid_status = validate_oid(children.value[0]);
    if (!oid_status.ok()) {
        return oid_status;
    }
    if (children.value.size() == 2U) {
        const Status parameter_status = validate_der_tree(children.value[1], 0U);
        if (!parameter_status.ok()) {
            return parameter_status;
        }
    }
    return status_ok();
}

Status validate_set_order(const std::vector<DerElement>& children) {
    for (std::size_t index = 1; index < children.size(); ++index) {
        if (compare_der_views(children[index - 1U].full, children[index].full) >= 0) {
            return status_failure(ErrorCode::NonMinimalDer, "DER SET OF elements are not canonically ordered");
        }
    }
    return status_ok();
}

Status validate_der_tree(const DerElement& element, std::size_t depth) {
    if (depth > kMaxDerDepth) {
        return status_failure(ErrorCode::InvalidDer, "DER nesting is too deep");
    }
    const std::uint8_t tag_class = static_cast<std::uint8_t>(element.tag & 0xc0U);
    const std::uint8_t tag_number = static_cast<std::uint8_t>(element.tag & 0x1fU);
    if (tag_class == 0U && (element.tag & kTagConstructedMask) != 0U &&
        tag_number != 16U && tag_number != 17U) {
        return status_failure(ErrorCode::InvalidDer,
                              "constructed encoding is forbidden for this DER universal type");
    }
    if ((element.tag & kTagConstructedMask) == 0U) {
        return status_ok();
    }
    auto children = read_children(element);
    if (!children.ok()) {
        return children.status;
    }
    for (const DerElement& child : children.value) {
        const Status child_status = validate_der_tree(child, depth + 1U);
        if (!child_status.ok()) {
            return child_status;
        }
    }
    return status_ok();
}

Status validate_implicit_set(const DerElement& element) {
    auto children = read_children(element);
    if (!children.ok()) {
        return children.status;
    }
    return validate_set_order(children.value);
}

Result<DerElement> parse_single_der(ByteView input) {
    std::size_t offset = 0;
    auto element = read_der_element(input, offset);
    if (!element.ok()) {
        return element;
    }
    if (offset != input.size) {
        return failure<DerElement>(ErrorCode::InvalidDer, "trailing bytes after DER element");
    }
    return element;
}

Status validate_signer_info(const DerElement& signer_info) {
    if (signer_info.tag != kTagSequence) {
        return status_failure(ErrorCode::InvalidPkcs7, "SignerInfo must be a SEQUENCE");
    }
    auto children = read_children(signer_info);
    if (!children.ok()) {
        return children.status;
    }
    if (children.value.size() < 5U) {
        return status_failure(ErrorCode::InvalidPkcs7, "SignerInfo is missing required fields");
    }

    auto signer_version = integer_to_u64(children.value[0]);
    if (!signer_version.ok()) {
        return signer_version.status;
    }
    if (signer_version.value < 1U || signer_version.value > 3U) {
        return status_failure(ErrorCode::InvalidPkcs7, "SignerInfo.version is unsupported");
    }
    const DerElement& sid = children.value[1];
    if (sid.tag != kTagSequence && sid.tag != kTagContext0Primitive) {
        return status_failure(ErrorCode::InvalidPkcs7, "SignerInfo.sid has an unsupported form");
    }
    if (sid.tag == kTagSequence) {
        const Status sid_status = validate_der_tree(sid, 0U);
        if (!sid_status.ok()) {
            return sid_status;
        }
    }

    std::size_t index = 2U;
    const Status digest_status = validate_algorithm_identifier(children.value[index]);
    if (!digest_status.ok()) {
        return digest_status;
    }
    ++index;

    if (index < children.value.size() && children.value[index].tag == kTagContext0Constructed) {
        const Status order_status = validate_implicit_set(children.value[index]);
        if (!order_status.ok()) {
            return order_status;
        }
        const Status attributes_status = validate_der_tree(children.value[index], 0U);
        if (!attributes_status.ok()) {
            return attributes_status;
        }
        ++index;
    }

    if (index + 1U >= children.value.size()) {
        return status_failure(ErrorCode::InvalidPkcs7, "SignerInfo is missing signature fields");
    }
    const Status signature_algorithm_status = validate_algorithm_identifier(children.value[index]);
    if (!signature_algorithm_status.ok()) {
        return signature_algorithm_status;
    }
    ++index;
    if (children.value[index].tag != kTagOctetString ||
        children.value[index].content.empty()) {
        return status_failure(ErrorCode::InvalidPkcs7, "SignerInfo.encryptedDigest is invalid");
    }
    ++index;

    if (index < children.value.size() && children.value[index].tag == kTagContext1Constructed) {
        const Status order_status = validate_implicit_set(children.value[index]);
        if (!order_status.ok()) {
            return order_status;
        }
        const Status attributes_status = validate_der_tree(children.value[index], 0U);
        if (!attributes_status.ok()) {
            return attributes_status;
        }
        ++index;
    }
    if (index != children.value.size()) {
        return status_failure(ErrorCode::InvalidPkcs7, "SignerInfo has trailing fields");
    }
    return status_ok();
}

Result<DerElement> parse_signed_data(ByteView content) {
    auto signed_data = parse_single_der(content);
    if (!signed_data.ok()) {
        return signed_data;
    }
    if (signed_data.value.tag != kTagSequence) {
        return failure<DerElement>(ErrorCode::InvalidPkcs7, "SignedData must be a SEQUENCE");
    }

    auto fields = read_children(signed_data.value);
    if (!fields.ok()) {
        return failure<DerElement>(fields.status.code, fields.status.message);
    }
    if (fields.value.size() < 4U || fields.value.size() > 6U) {
        return failure<DerElement>(ErrorCode::InvalidPkcs7, "SignedData has an invalid field count");
    }

    auto version = integer_to_u64(fields.value[0]);
    if (!version.ok()) {
        return failure<DerElement>(version.status.code, version.status.message);
    }
    if (version.value < 1U || version.value > 5U) {
        return failure<DerElement>(ErrorCode::InvalidPkcs7, "SignedData version is unsupported");
    }

    if (fields.value[1].tag != kTagSet) {
        return failure<DerElement>(ErrorCode::InvalidPkcs7, "SignedData.digestAlgorithms must be a SET");
    }
    auto digest_algorithms = read_children(fields.value[1]);
    if (!digest_algorithms.ok()) {
        return failure<DerElement>(digest_algorithms.status.code, digest_algorithms.status.message);
    }
    if (digest_algorithms.value.empty()) {
        return failure<DerElement>(ErrorCode::InvalidPkcs7, "SignedData.digestAlgorithms is empty");
    }
    Status order_status = validate_set_order(digest_algorithms.value);
    if (!order_status.ok()) {
        return failure<DerElement>(order_status.code, order_status.message);
    }
    for (const DerElement& algorithm : digest_algorithms.value) {
        const Status algorithm_status = validate_algorithm_identifier(algorithm);
        if (!algorithm_status.ok()) {
            return failure<DerElement>(algorithm_status.code, algorithm_status.message);
        }
    }

    const DerElement& encap = fields.value[2];
    if (encap.tag != kTagSequence) {
        return failure<DerElement>(ErrorCode::InvalidPkcs7, "encapContentInfo must be a SEQUENCE");
    }
    auto encap_fields = read_children(encap);
    if (!encap_fields.ok()) {
        return failure<DerElement>(encap_fields.status.code, encap_fields.status.message);
    }
    if (encap_fields.value.empty()) {
        return failure<DerElement>(ErrorCode::InvalidPkcs7, "encapContentInfo is empty");
    }
    const Status content_type_status = validate_oid(encap_fields.value[0]);
    if (!content_type_status.ok()) {
        return failure<DerElement>(content_type_status.code, content_type_status.message);
    }
    if (!oid_equals(encap_fields.value[0], ByteView(kOidPkcs7Data))) {
        return failure<DerElement>(ErrorCode::InvalidPkcs7, "encapContentInfo must use id-data");
    }
    if (encap_fields.value.size() != 1U) {
        return failure<DerElement>(ErrorCode::EmbeddedContent, "encapContentInfo must not embed content");
    }

    std::size_t index = 3U;
    if (index < fields.value.size() && fields.value[index].tag == kTagContext0Constructed) {
        auto certificate_fields = read_children(fields.value[index]);
        if (!certificate_fields.ok()) {
            return failure<DerElement>(certificate_fields.status.code, certificate_fields.status.message);
        }
        if (certificate_fields.value.empty()) {
            return failure<DerElement>(ErrorCode::InvalidPkcs7, "SignedData.certificates is empty");
        }
        order_status = validate_set_order(certificate_fields.value);
        if (!order_status.ok()) {
            return failure<DerElement>(order_status.code, order_status.message);
        }
        for (const DerElement& certificate : certificate_fields.value) {
            const Status tree_status = validate_der_tree(certificate, 0U);
            if (!tree_status.ok()) {
                return failure<DerElement>(tree_status.code, tree_status.message);
            }
        }
        ++index;
    }

    if (index < fields.value.size() && fields.value[index].tag == kTagContext1Constructed) {
        auto crl_fields = read_children(fields.value[index]);
        if (!crl_fields.ok()) {
            return failure<DerElement>(crl_fields.status.code, crl_fields.status.message);
        }
        order_status = validate_set_order(crl_fields.value);
        if (!order_status.ok()) {
            return failure<DerElement>(order_status.code, order_status.message);
        }
        for (const DerElement& crl : crl_fields.value) {
            const Status tree_status = validate_der_tree(crl, 0U);
            if (!tree_status.ok()) {
                return failure<DerElement>(tree_status.code, tree_status.message);
            }
        }
        ++index;
    }

    if (index + 1U != fields.value.size() || fields.value[index].tag != kTagSet) {
        return failure<DerElement>(ErrorCode::InvalidPkcs7, "SignedData.signerInfos is invalid");
    }
    auto signer_infos = read_children(fields.value[index]);
    if (!signer_infos.ok()) {
        return failure<DerElement>(signer_infos.status.code, signer_infos.status.message);
    }
    if (signer_infos.value.empty()) {
        return failure<DerElement>(ErrorCode::InvalidPkcs7, "SignedData.signerInfos is empty");
    }
    order_status = validate_set_order(signer_infos.value);
    if (!order_status.ok()) {
        return failure<DerElement>(order_status.code, order_status.message);
    }
    for (const DerElement& signer_info : signer_infos.value) {
        const Status signer_status = validate_signer_info(signer_info);
        if (!signer_status.ok()) {
            return failure<DerElement>(signer_status.code, signer_status.message);
        }
    }

    return success(signed_data.value);
}

Status validate_x509_certificate(ByteView certificate) {
    auto element = parse_single_der(certificate);
    if (!element.ok()) {
        return element.status;
    }
    if (element.value.tag != kTagSequence) {
        return status_failure(ErrorCode::InvalidSignatureData, "X.509 certificate must be a SEQUENCE");
    }
    return validate_der_tree(element.value, 0U);
}

bool same_guid(const Guid& lhs, const Guid& rhs) noexcept {
    return lhs == rhs;
}

bool same_entry(const Guid& type, ByteView lhs, ByteView rhs) noexcept {
    return type.bytes.size() == 16U && lhs.size == rhs.size && compare_der_views(lhs, rhs) == 0;
}

void append_guid(Bytes& output, const Guid& guid) {
    output.insert(output.end(), guid.bytes.begin(), guid.bytes.end());
}

void append_u32_le(Bytes& output, std::uint32_t value) {
    output.push_back(static_cast<std::uint8_t>(value & 0xffU));
    output.push_back(static_cast<std::uint8_t>((value >> 8U) & 0xffU));
    output.push_back(static_cast<std::uint8_t>((value >> 16U) & 0xffU));
    output.push_back(static_cast<std::uint8_t>((value >> 24U) & 0xffU));
}

struct OutputList {
    Guid type;
    Bytes header;
    std::size_t entry_size = 0;
    std::vector<Bytes> entries;
};

bool contains_entry(const std::vector<OutputList>& lists, const Guid& type, ByteView entry) {
    for (const OutputList& list : lists) {
        if (!same_guid(list.type, type)) {
            continue;
        }
        for (const Bytes& candidate : list.entries) {
            if (same_entry(type, ByteView(candidate), entry)) {
                return true;
            }
        }
    }
    return false;
}

OutputList* find_list(std::vector<OutputList>& lists, const SignatureList& source) {
    if (source.signatures.empty()) {
        return nullptr;
    }
    const std::size_t entry_size = source.signatures.front().bytes.size;
    for (OutputList& candidate : lists) {
        if (!same_guid(candidate.type, source.signature_type) ||
            candidate.header.size() != source.signature_header.size ||
            candidate.entry_size != entry_size) {
            continue;
        }
        if (candidate.header.empty() ||
            std::equal(candidate.header.begin(), candidate.header.end(),
                       source.signature_header.bytes)) {
            return &candidate;
        }
    }
    return nullptr;
}

Result<Bytes> serialize_lists(const std::vector<OutputList>& lists) {
    Bytes output;
    for (const OutputList& list : lists) {
        std::size_t total = 28U;
        if (!checked_add(total, list.header.size(), total)) {
            return failure<Bytes>(ErrorCode::InvalidLength, "signature list size overflow");
        }
        for (const Bytes& entry : list.entries) {
            if (!checked_add(total, entry.size(), total)) {
                return failure<Bytes>(ErrorCode::InvalidLength, "signature list size overflow");
            }
        }
        if (total > static_cast<std::size_t>(std::numeric_limits<std::uint32_t>::max())) {
            return failure<Bytes>(ErrorCode::InvalidLength, "signature list exceeds UINT32_MAX");
        }
        if (list.entries.empty()) {
            return failure<Bytes>(ErrorCode::InvalidSignatureList, "signature list must contain entries");
        }
        const std::size_t entry_size = list.entries.front().size();
        for (const Bytes& entry : list.entries) {
            if (entry.size() != entry_size) {
                return failure<Bytes>(ErrorCode::InvalidSignatureList, "signature entry sizes differ");
            }
        }
        if (entry_size > static_cast<std::size_t>(std::numeric_limits<std::uint32_t>::max())) {
            return failure<Bytes>(ErrorCode::InvalidLength, "signature entry exceeds UINT32_MAX");
        }

        append_guid(output, list.type);
        append_u32_le(output, static_cast<std::uint32_t>(total));
        append_u32_le(output, static_cast<std::uint32_t>(list.header.size()));
        append_u32_le(output, static_cast<std::uint32_t>(entry_size));
        output.insert(output.end(), list.header.begin(), list.header.end());
        for (const Bytes& entry : list.entries) {
            output.insert(output.end(), entry.begin(), entry.end());
        }
    }
    return success(std::move(output));
}

bool store_matches_signers(ByteView store,
                           const std::vector<SignerIdentity>& signers,
                           bool& matched,
                           Status& error) {
    auto parsed = parse_signature_lists(store);
    if (!parsed.ok()) {
        error = parsed.status;
        return false;
    }
    for (const SignatureList& list : parsed.value.lists) {
        for (const SignatureListEntry& entry : list.signatures) {
            if (same_guid(list.signature_type, kEfiCertSha256Guid)) {
                for (const SignerIdentity& signer : signers) {
                    if (signer.has_certificate_sha256 &&
                        std::equal(entry.bytes.bytes, entry.bytes.bytes + entry.bytes.size,
                                   signer.certificate_sha256.begin())) {
                        matched = true;
                        return true;
                    }
                }
            } else if (same_guid(list.signature_type, kEfiCertX509Guid)) {
                for (const SignerIdentity& signer : signers) {
                    if (signer.certificate_der.size() == entry.bytes.size &&
                        std::equal(signer.certificate_der.begin(), signer.certificate_der.end(),
                                   entry.bytes.bytes)) {
                        matched = true;
                        return true;
                    }
                }
            } else if (same_guid(list.signature_type, kEfiCertX509Sha256Guid)) {
                auto x509_entry = parse_x509_sha256_entry(entry.bytes);
                if (!x509_entry.ok()) {
                    error = x509_entry.status;
                    return false;
                }
                for (const SignerIdentity& signer : signers) {
                    if (signer.has_tbs_certificate_sha256 &&
                        signer.tbs_certificate_sha256 == x509_entry.value.to_be_signed_hash) {
                        matched = true;
                        return true;
                    }
                }
            }
        }
    }
    return true;
}

bool valid_utf16_name(std::string_view name) {
    if (name.empty() || (name.size() % 2U) != 0U) {
        return false;
    }
    const auto* bytes = reinterpret_cast<const std::uint8_t*>(name.data());
    for (std::size_t offset = 0; offset < name.size(); offset += 2U) {
        const std::uint16_t unit = static_cast<std::uint16_t>(
            static_cast<std::uint16_t>(bytes[offset]) |
            static_cast<std::uint16_t>(static_cast<std::uint16_t>(bytes[offset + 1U]) << 8U));
        if (unit == 0U) {
            return false;
        }
        if (unit >= 0xd800U && unit <= 0xdbffU) {
            if (offset + 3U >= name.size()) {
                return false;
            }
            const std::uint16_t low = static_cast<std::uint16_t>(
                static_cast<std::uint16_t>(bytes[offset + 2U]) |
                static_cast<std::uint16_t>(static_cast<std::uint16_t>(bytes[offset + 3U]) << 8U));
            if (low < 0xdc00U || low > 0xdfffU) {
                return false;
            }
            offset += 2U;
        } else if (unit >= 0xdc00U && unit <= 0xdfffU) {
            return false;
        }
    }
    return true;
}

Result<SignatureLists> parse_signature_lists_impl(ByteView data) {
    SignatureLists result;
    std::size_t offset = 0;
    while (offset < data.size) {
        if (data.size - offset < 28U) {
            return failure<SignatureLists>(ErrorCode::Truncated, "truncated EFI_SIGNATURE_LIST header");
        }
        const Guid type = read_guid(data, offset);
        const std::uint32_t list_size = read_u32(data, offset + 16U);
        const std::uint32_t header_size = read_u32(data, offset + 20U);
        const std::uint32_t signature_size = read_u32(data, offset + 24U);
        if (list_size < 28U) {
            return failure<SignatureLists>(ErrorCode::InvalidSignatureList, "SignatureListSize is smaller than its header");
        }
        if (static_cast<std::size_t>(list_size) > data.size - offset) {
            return failure<SignatureLists>(ErrorCode::Truncated, "SignatureListSize extends past input");
        }
        if (signature_size == 0U) {
            return failure<SignatureLists>(ErrorCode::InvalidSignatureList, "SignatureSize cannot be zero");
        }
        if (static_cast<std::size_t>(header_size) > static_cast<std::size_t>(list_size) - 28U) {
            return failure<SignatureLists>(ErrorCode::InvalidSignatureList, "SignatureHeaderSize exceeds list");
        }
        const std::size_t signature_bytes_size =
            static_cast<std::size_t>(list_size) - 28U - static_cast<std::size_t>(header_size);
        if ((signature_bytes_size % static_cast<std::size_t>(signature_size)) != 0U) {
            return failure<SignatureLists>(ErrorCode::InvalidSignatureList, "SignatureSize does not divide list payload");
        }
        const std::size_t count = signature_bytes_size / static_cast<std::size_t>(signature_size);
        if (count == 0U) {
            return failure<SignatureLists>(ErrorCode::InvalidSignatureList, "signature list has no entries");
        }

        SignatureList list;
        list.signature_type = type;
        list.signature_header = read_bytes(data, offset + 28U, static_cast<std::size_t>(header_size));
        std::size_t entry_offset = offset + 28U + static_cast<std::size_t>(header_size);
        for (std::size_t index = 0; index < count; ++index) {
            const ByteView entry = read_bytes(data, entry_offset, static_cast<std::size_t>(signature_size));
            if (same_guid(type, kEfiCertSha256Guid)) {
                if (signature_size != 32U) {
                    return failure<SignatureLists>(ErrorCode::InvalidSignatureData, "SHA256 signature must be 32 bytes");
                }
            } else if (same_guid(type, kEfiCertX509Guid)) {
                const Status cert_status = validate_x509_certificate(entry);
                if (!cert_status.ok()) {
                    return failure<SignatureLists>(cert_status.code, cert_status.message);
                }
            } else if (same_guid(type, kEfiCertX509Sha256Guid)) {
                auto x509_entry = parse_x509_sha256_entry(entry);
                if (!x509_entry.ok()) {
                    return failure<SignatureLists>(x509_entry.status.code, x509_entry.status.message);
                }
            } else {
                return failure<SignatureLists>(ErrorCode::UnsupportedSignatureType, "unsupported SignatureType");
            }
            list.signatures.push_back(SignatureListEntry{entry});
            entry_offset += static_cast<std::size_t>(signature_size);
            ++result.signature_count;
        }
        result.lists.push_back(std::move(list));
        offset += static_cast<std::size_t>(list_size);
    }
    return success(std::move(result));
}

}  // namespace

const char* error_code_name(ErrorCode code) noexcept {
    switch (code) {
        case ErrorCode::None:
            return "none";
        case ErrorCode::Truncated:
            return "truncated";
        case ErrorCode::InvalidLength:
            return "invalid_length";
        case ErrorCode::InvalidTime:
            return "invalid_time";
        case ErrorCode::NonCanonicalTime:
            return "non_canonical_time";
        case ErrorCode::Rollback:
            return "rollback";
        case ErrorCode::InvalidGuid:
            return "invalid_guid";
        case ErrorCode::InvalidDer:
            return "invalid_der";
        case ErrorCode::IndefiniteLength:
            return "indefinite_length";
        case ErrorCode::NonMinimalDer:
            return "non_minimal_der";
        case ErrorCode::EmbeddedContent:
            return "embedded_content";
        case ErrorCode::InvalidPkcs7:
            return "invalid_pkcs7";
        case ErrorCode::InvalidSignatureList:
            return "invalid_signature_list";
        case ErrorCode::UnsupportedSignatureType:
            return "unsupported_signature_type";
        case ErrorCode::InvalidSignatureData:
            return "invalid_signature_data";
        case ErrorCode::InvalidVariableName:
            return "invalid_variable_name";
        case ErrorCode::MissingTimeAuthAttribute:
            return "missing_time_auth_attribute";
        case ErrorCode::UnsupportedAttribute:
            return "unsupported_attribute";
        case ErrorCode::AuthorizationDenied:
            return "authorization_denied";
        case ErrorCode::VerificationFailed:
            return "verification_failed";
        case ErrorCode::InvalidArgument:
            return "invalid_argument";
    }
    return "unknown";
}

bool is_valid_efi_time(const EfiTime& time) noexcept {
    if (time.year < 1900U || time.year > 9999U || time.month < 1U || time.month > 12U) {
        return false;
    }
    if (time.day < 1U || time.day > days_in_month(time.year, time.month)) {
        return false;
    }
    return time.hour <= 23U && time.minute <= 59U && time.second <= 59U &&
           time.pad1 == 0U && time.nanosecond == 0U && time.timezone == 0 &&
           time.daylight == 0U && time.pad2 == 0U;
}

int compare_efi_time(const EfiTime& lhs, const EfiTime& rhs) noexcept {
    if (lhs.year != rhs.year) {
        return lhs.year < rhs.year ? -1 : 1;
    }
    if (lhs.month != rhs.month) {
        return lhs.month < rhs.month ? -1 : 1;
    }
    if (lhs.day != rhs.day) {
        return lhs.day < rhs.day ? -1 : 1;
    }
    if (lhs.hour != rhs.hour) {
        return lhs.hour < rhs.hour ? -1 : 1;
    }
    if (lhs.minute != rhs.minute) {
        return lhs.minute < rhs.minute ? -1 : 1;
    }
    if (lhs.second != rhs.second) {
        return lhs.second < rhs.second ? -1 : 1;
    }
    if (lhs.nanosecond != rhs.nanosecond) {
        return lhs.nanosecond < rhs.nanosecond ? -1 : 1;
    }
    if (lhs.timezone != rhs.timezone) {
        return lhs.timezone < rhs.timezone ? -1 : 1;
    }
    return 0;
}

bool operator<(const EfiTime& lhs, const EfiTime& rhs) noexcept {
    return compare_efi_time(lhs, rhs) < 0;
}

bool operator<=(const EfiTime& lhs, const EfiTime& rhs) noexcept {
    return compare_efi_time(lhs, rhs) <= 0;
}

Result<EfiTime> parse_efi_time(ByteView input) {
    TimePolicy policy;
    return parse_efi_time_with_policy(input, policy);
}

Result<std::array<std::uint8_t, 16>> serialize_efi_time(const EfiTime& time) {
    if (!is_valid_efi_time(time)) {
        return failure<std::array<std::uint8_t, 16>>(
            ErrorCode::NonCanonicalTime, "refusing to serialize a non-canonical EFI_TIME");
    }
    std::array<std::uint8_t, 16> output{};
    output[0] = static_cast<std::uint8_t>(time.year & 0xffU);
    output[1] = static_cast<std::uint8_t>((time.year >> 8U) & 0xffU);
    output[2] = time.month;
    output[3] = time.day;
    output[4] = time.hour;
    output[5] = time.minute;
    output[6] = time.second;
    output[7] = time.pad1;
    output[8] = static_cast<std::uint8_t>(time.nanosecond & 0xffU);
    output[9] = static_cast<std::uint8_t>((time.nanosecond >> 8U) & 0xffU);
    output[10] = static_cast<std::uint8_t>((time.nanosecond >> 16U) & 0xffU);
    output[11] = static_cast<std::uint8_t>((time.nanosecond >> 24U) & 0xffU);
    const std::uint16_t timezone_bits = static_cast<std::uint16_t>(time.timezone);
    output[12] = static_cast<std::uint8_t>(timezone_bits & 0xffU);
    output[13] = static_cast<std::uint8_t>((timezone_bits >> 8U) & 0xffU);
    output[14] = time.daylight;
    output[15] = time.pad2;
    return success(output);
}

Result<AuthDescriptor> parse_authentication_2(ByteView payload) {
    if (payload.size < 40U || payload.bytes == nullptr) {
        return failure<AuthDescriptor>(ErrorCode::Truncated, "EFI_VARIABLE_AUTHENTICATION_2 is truncated");
    }
    auto timestamp = parse_efi_time(payload.first(16U));
    if (!timestamp.ok()) {
        return failure<AuthDescriptor>(timestamp.status.code, timestamp.status.message);
    }

    const std::uint32_t auth_info_size = read_u32(payload, 16U);
    if (auth_info_size < 24U) {
        return failure<AuthDescriptor>(ErrorCode::InvalidLength, "WIN_CERTIFICATE dwLength is smaller than its header");
    }
    std::size_t auth_end = 0U;
    if (!checked_add(16U, static_cast<std::size_t>(auth_info_size), auth_end)) {
        return failure<AuthDescriptor>(ErrorCode::InvalidLength, "WIN_CERTIFICATE size overflows");
    }
    if (auth_end > payload.size) {
        return failure<AuthDescriptor>(ErrorCode::Truncated, "WIN_CERTIFICATE extends past input");
    }
    if (read_u16(payload, 20U) != 0x0200U) {
        return failure<AuthDescriptor>(ErrorCode::InvalidLength, "WIN_CERTIFICATE wRevision must be 0x0200");
    }
    if (read_u16(payload, 22U) != 0x0ef1U) {
        return failure<AuthDescriptor>(ErrorCode::InvalidLength, "WIN_CERTIFICATE wCertificateType must be 0x0EF1");
    }
    const Guid cert_type = read_guid(payload, 24U);
    if (!same_guid(cert_type, kEfiCertPkcs7Guid)) {
        return failure<AuthDescriptor>(ErrorCode::InvalidGuid, "CertType is not EFI_CERT_TYPE_PKCS7_GUID");
    }

    AuthDescriptor descriptor;
    descriptor.timestamp = timestamp.value;
    descriptor.cert_type = cert_type;
    descriptor.auth_info_size = auth_info_size;
    descriptor.certificate = read_bytes(payload, 40U, static_cast<std::size_t>(auth_info_size) - 24U);
    descriptor.new_data = payload.subview(auth_end);
    return success(descriptor);
}

Result<Pkcs7Info> parse_pkcs7_content_info(ByteView certificate) {
    auto content_info = parse_single_der(certificate);
    if (!content_info.ok()) {
        return failure<Pkcs7Info>(content_info.status.code, content_info.status.message);
    }
    if (content_info.value.tag != kTagSequence) {
        return failure<Pkcs7Info>(ErrorCode::InvalidPkcs7, "ContentInfo must be a SEQUENCE");
    }
    auto content_fields = read_children(content_info.value);
    if (!content_fields.ok()) {
        return failure<Pkcs7Info>(content_fields.status.code, content_fields.status.message);
    }
    if (content_fields.value.size() != 2U) {
        return failure<Pkcs7Info>(ErrorCode::InvalidPkcs7, "ContentInfo must contain exactly two fields");
    }
    const Status content_type_status = validate_oid(content_fields.value[0]);
    if (!content_type_status.ok()) {
        return failure<Pkcs7Info>(content_type_status.code, content_type_status.message);
    }
    if (!oid_equals(content_fields.value[0], ByteView(kOidPkcs7SignedData))) {
        return failure<Pkcs7Info>(ErrorCode::InvalidPkcs7, "ContentInfo must be PKCS#7 signedData");
    }
    if (content_fields.value[1].tag != kTagContext0Constructed) {
        return failure<Pkcs7Info>(ErrorCode::InvalidPkcs7, "ContentInfo.content must be [0] EXPLICIT");
    }

    auto signed_data = parse_signed_data(content_fields.value[1].content);
    if (!signed_data.ok()) {
        return failure<Pkcs7Info>(signed_data.status.code, signed_data.status.message);
    }

    auto signed_fields = read_children(signed_data.value);
    if (!signed_fields.ok()) {
        return failure<Pkcs7Info>(signed_fields.status.code, signed_fields.status.message);
    }

    Pkcs7Info info;
    info.content_info = content_info.value.full;
    info.signed_data = signed_data.value.full;
    info.digest_algorithms = signed_fields.value[1].full;
    std::size_t index = 3U;
    if (index < signed_fields.value.size() &&
        signed_fields.value[index].tag == kTagContext0Constructed) {
        info.certificates = signed_fields.value[index].full;
        ++index;
    }
    if (index < signed_fields.value.size() &&
        signed_fields.value[index].tag == kTagContext1Constructed) {
        ++index;
    }
    if (index >= signed_fields.value.size()) {
        return failure<Pkcs7Info>(ErrorCode::InvalidPkcs7, "SignedData.signerInfos is missing");
    }
    info.signer_infos = signed_fields.value[index].full;

    auto encap_fields = read_children(signed_fields.value[2]);
    if (!encap_fields.ok() || encap_fields.value.empty()) {
        return failure<Pkcs7Info>(ErrorCode::InvalidPkcs7, "encapContentInfo is invalid");
    }
    info.encap_content_type = encap_fields.value[0].full;
    return success(std::move(info));
}

Result<X509Sha256Entry> parse_x509_sha256_entry(ByteView entry) {
    if (entry.size != 64U || entry.bytes == nullptr) {
        return failure<X509Sha256Entry>(ErrorCode::InvalidSignatureData,
                                        "EFI_CERT_X509_SHA256 entry must be 64 bytes");
    }
    X509Sha256Entry parsed;
    parsed.hash_type = read_guid(entry, 0U);
    if (!same_guid(parsed.hash_type, kEfiCertSha256Guid)) {
        return failure<X509Sha256Entry>(ErrorCode::InvalidSignatureData,
                                        "EFI_CERT_X509_SHA256 HashType must be SHA256");
    }
    std::copy(entry.bytes + 16U, entry.bytes + 48U, parsed.to_be_signed_hash.begin());

    TimePolicy policy;
    policy.require_zero_subseconds = false;
    policy.require_zero_timezone = false;
    policy.require_zero_daylight = false;
    policy.allow_unspecified_timezone = true;
    auto time = parse_efi_time_with_policy(entry.subview(48U, 16U), policy);
    if (!time.ok()) {
        return failure<X509Sha256Entry>(time.status.code, time.status.message);
    }
    parsed.revocation_time = time.value;
    return success(parsed);
}

Result<SignatureLists> parse_signature_lists(ByteView data) {
    return parse_signature_lists_impl(data);
}

Result<Bytes> merge_signature_lists(ByteView existing, ByteView additions) {
    auto existing_lists = parse_signature_lists_impl(existing);
    if (!existing_lists.ok()) {
        return failure<Bytes>(existing_lists.status.code, existing_lists.status.message);
    }
    auto added_lists = parse_signature_lists_impl(additions);
    if (!added_lists.ok()) {
        return failure<Bytes>(added_lists.status.code, added_lists.status.message);
    }

    std::vector<OutputList> output;
    auto add_entries = [&output](const SignatureList& list) -> Status {
        for (const SignatureListEntry& entry : list.signatures) {
            if (contains_entry(output, list.signature_type, entry.bytes)) {
                continue;
            }
            OutputList* target = find_list(output, list);
            if (target == nullptr) {
                OutputList created;
                created.type = list.signature_type;
                created.entry_size = entry.bytes.size;
                if (list.signature_header.size != 0U) {
                    created.header.assign(list.signature_header.bytes,
                                          list.signature_header.bytes +
                                              list.signature_header.size);
                }
                output.push_back(std::move(created));
                target = &output.back();
            }
            if (entry.bytes.size != 0U) {
                target->entries.emplace_back(entry.bytes.bytes,
                                             entry.bytes.bytes + entry.bytes.size);
            }
        }
        return status_ok();
    };

    for (const SignatureList& list : existing_lists.value.lists) {
        const Status status = add_entries(list);
        if (!status.ok()) {
            return failure<Bytes>(status.code, status.message);
        }
    }
    for (const SignatureList& list : added_lists.value.lists) {
        const Status status = add_entries(list);
        if (!status.ok()) {
            return failure<Bytes>(status.code, status.message);
        }
    }
    return serialize_lists(output);
}

const char* variable_role_name(VariableRole role) noexcept {
    switch (role) {
        case VariableRole::Pk:
            return "PK";
        case VariableRole::Kek:
            return "KEK";
        case VariableRole::Db:
            return "db";
        case VariableRole::Dbx:
            return "dbx";
        case VariableRole::Unknown:
            return "unknown";
    }
    return "unknown";
}

std::string_view variable_name_utf16le(VariableRole role) noexcept {
    switch (role) {
        case VariableRole::Pk:
            return std::string_view("P\0K\0", 4U);
        case VariableRole::Kek:
            return std::string_view("K\0E\0K\0", 6U);
        case VariableRole::Db:
            return std::string_view("d\0b\0", 4U);
        case VariableRole::Dbx:
            return std::string_view("d\0b\0x\0", 6U);
        case VariableRole::Unknown:
            return std::string_view();
    }
    return std::string_view();
}

Result<VariableRole> classify_variable_name(std::string_view name) {
    if (name == variable_name_utf16le(VariableRole::Pk)) {
        return success(VariableRole::Pk);
    }
    if (name == variable_name_utf16le(VariableRole::Kek)) {
        return success(VariableRole::Kek);
    }
    if (name == variable_name_utf16le(VariableRole::Db)) {
        return success(VariableRole::Db);
    }
    if (name == variable_name_utf16le(VariableRole::Dbx)) {
        return success(VariableRole::Dbx);
    }
    return failure<VariableRole>(ErrorCode::InvalidVariableName, "variable is not one of PK/KEK/db/dbx");
}

Result<Bytes> build_signed_payload(std::string_view variable_name_utf16le,
                                   const Guid& vendor_guid,
                                   std::uint32_t attributes,
                                   const EfiTime& timestamp,
                                   ByteView new_data) {
    if (!valid_utf16_name(variable_name_utf16le)) {
        return failure<Bytes>(ErrorCode::InvalidVariableName,
                              "variable name must be canonical UTF-16LE without a NUL terminator");
    }
    auto serialized_time = serialize_efi_time(timestamp);
    if (!serialized_time.ok()) {
        return failure<Bytes>(serialized_time.status.code, serialized_time.status.message);
    }

    std::size_t capacity = variable_name_utf16le.size();
    if (!checked_add(capacity, 36U, capacity) ||
        !checked_add(capacity, new_data.size, capacity)) {
        return failure<Bytes>(ErrorCode::InvalidLength, "signed payload size overflows");
    }
    Bytes output;
    output.reserve(capacity);
    output.insert(output.end(), variable_name_utf16le.begin(), variable_name_utf16le.end());
    output.insert(output.end(), vendor_guid.bytes.begin(), vendor_guid.bytes.end());
    append_u32_le(output, attributes);
    output.insert(output.end(), serialized_time.value.begin(), serialized_time.value.end());
    if (!new_data.empty()) {
        output.insert(output.end(), new_data.bytes, new_data.bytes + new_data.size);
    }
    return success(std::move(output));
}

Result<bool> signer_is_authorized(const AuthorizationInputs& inputs) {
    if (inputs.role == VariableRole::Unknown || inputs.verified_signers == nullptr) {
        return failure<bool>(ErrorCode::InvalidArgument, "authorization input is incomplete");
    }
    if (inputs.verified_signers->empty()) {
        return success(false);
    }
    if (inputs.role == VariableRole::Pk &&
        inputs.pk_data.empty() &&
        inputs.allow_initial_pk_enrollment) {
        return success(true);
    }

    std::vector<ByteView> trust_anchors;
    switch (inputs.role) {
        case VariableRole::Pk:
            trust_anchors.push_back(inputs.pk_data);
            break;
        case VariableRole::Kek:
            trust_anchors.push_back(inputs.pk_data);
            trust_anchors.push_back(inputs.kek_data);
            break;
        case VariableRole::Db:
        case VariableRole::Dbx:
            trust_anchors.push_back(inputs.pk_data);
            trust_anchors.push_back(inputs.kek_data);
            trust_anchors.push_back(inputs.db_data);
            break;
        case VariableRole::Unknown:
            return failure<bool>(ErrorCode::InvalidArgument, "unknown variable role");
    }

    for (const ByteView anchor : trust_anchors) {
        if (anchor.empty()) {
            continue;
        }
        bool matched = false;
        Status error;
        if (!store_matches_signers(anchor, *inputs.verified_signers, matched, error)) {
            return failure<bool>(error.code, error.message);
        }
        if (matched) {
            return success(true);
        }
    }
    return success(false);
}

VariableStore::VariableStore(bool allow_initial_pk_enrollment)
    : allow_initial_pk_enrollment_(allow_initial_pk_enrollment) {}

bool VariableStore::allow_initial_pk_enrollment() const noexcept {
    return allow_initial_pk_enrollment_;
}

void VariableStore::set_allow_initial_pk_enrollment(bool value) noexcept {
    allow_initial_pk_enrollment_ = value;
}

bool VariableStore::is_known_role(VariableRole role) noexcept {
    return role != VariableRole::Unknown;
}

std::size_t VariableStore::index_of(VariableRole role) noexcept {
    switch (role) {
        case VariableRole::Pk:
            return 0U;
        case VariableRole::Kek:
            return 1U;
        case VariableRole::Db:
            return 2U;
        case VariableRole::Dbx:
            return 3U;
        case VariableRole::Unknown:
            return 0U;
    }
    return 0U;
}

Status VariableStore::seed(VariableRole role, const EfiTime& timestamp, ByteView data) {
    if (!is_known_role(role)) {
        return status_failure(ErrorCode::InvalidArgument, "seed role is unknown");
    }
    if (!is_valid_efi_time(timestamp)) {
        return status_failure(ErrorCode::NonCanonicalTime, "seed timestamp is not canonical");
    }
    auto parsed = parse_signature_lists_impl(data);
    if (!parsed.ok()) {
        return parsed.status;
    }
    StoredVariable& variable = variables_[index_of(role)];
    variable.present = true;
    variable.timestamp = timestamp;
    variable.data = copy_bytes(data);
    return status_ok();
}

Status VariableStore::clear(VariableRole role) {
    if (!is_known_role(role)) {
        return status_failure(ErrorCode::InvalidArgument, "clear role is unknown");
    }
    variables_[index_of(role)] = StoredVariable{};
    return status_ok();
}

const StoredVariable& VariableStore::get(VariableRole role) const {
    static const StoredVariable kEmpty;
    if (!is_known_role(role)) {
        return kEmpty;
    }
    return variables_[index_of(role)];
}

Result<AppliedUpdate> VariableStore::apply(std::string_view variable_name_utf16le,
                                           const Guid& vendor_guid,
                                           std::uint32_t attributes,
                                           ByteView authentication_payload,
                                           const VerifyCallback& verify) {
    auto role = classify_variable_name(variable_name_utf16le);
    if (!role.ok()) {
        return failure<AppliedUpdate>(role.status.code, role.status.message);
    }
    if ((attributes & kEfiVariableTimeBasedAuthenticatedWriteAccess) == 0U) {
        return failure<AppliedUpdate>(ErrorCode::MissingTimeAuthAttribute,
                                      "EFI_VARIABLE_TIME_BASED_AUTHENTICATED_WRITE_ACCESS is required");
    }
    if ((attributes & kEfiVariableEnhancedAuthenticatedAccess) != 0U) {
        return failure<AppliedUpdate>(ErrorCode::UnsupportedAttribute,
                                      "enhanced authenticated access is not supported");
    }
    if (!verify) {
        return failure<AppliedUpdate>(ErrorCode::InvalidArgument, "verification callback is empty");
    }

    auto authentication = parse_authentication_2(authentication_payload);
    if (!authentication.ok()) {
        return failure<AppliedUpdate>(authentication.status.code, authentication.status.message);
    }
    auto pkcs7 = parse_pkcs7_content_info(authentication.value.certificate);
    if (!pkcs7.ok()) {
        return failure<AppliedUpdate>(pkcs7.status.code, pkcs7.status.message);
    }

    auto new_lists = parse_signature_lists_impl(authentication.value.new_data);
    if (!new_lists.ok()) {
        return failure<AppliedUpdate>(new_lists.status.code, new_lists.status.message);
    }

    const bool append = (attributes & kEfiVariableAppendWrite) != 0U;
    if (append && authentication.value.new_data.empty()) {
        return failure<AppliedUpdate>(ErrorCode::InvalidSignatureList,
                                      "append write must contain a signature list");
    }

    const StoredVariable old_variable = variables_[index_of(role.value)];
    if (old_variable.present && !(old_variable.timestamp < authentication.value.timestamp)) {
        return failure<AppliedUpdate>(ErrorCode::Rollback,
                                      "new timestamp must be strictly greater than the stored timestamp");
    }

    Bytes resulting_data;
    if (append && old_variable.present) {
        auto merged = merge_signature_lists(ByteView(old_variable.data),
                                            authentication.value.new_data);
        if (!merged.ok()) {
            return failure<AppliedUpdate>(merged.status.code, merged.status.message);
        }
        resulting_data = std::move(merged.value);
    } else {
        resulting_data = copy_bytes(authentication.value.new_data);
    }

    auto signed_payload = build_signed_payload(variable_name_utf16le,
                                               vendor_guid,
                                               attributes,
                                               authentication.value.timestamp,
                                               authentication.value.new_data);
    if (!signed_payload.ok()) {
        return failure<AppliedUpdate>(signed_payload.status.code, signed_payload.status.message);
    }

    SignatureVerificationRequest request;
    request.variable_name_utf16le = variable_name_utf16le;
    request.vendor_guid = vendor_guid;
    request.attributes = attributes;
    request.timestamp = authentication.value.timestamp;
    request.new_data = authentication.value.new_data;
    request.signed_data = ByteView(signed_payload.value);
    request.pkcs7 = pkcs7.value;

    const SignatureVerification verification = verify(request);
    if (!verification.valid) {
        const std::string message = verification.error.empty()
                                        ? "signature verification failed"
                                        : "signature verification failed: " + verification.error;
        return failure<AppliedUpdate>(ErrorCode::VerificationFailed, message);
    }
    if (verification.verified_signers.empty()) {
        return failure<AppliedUpdate>(ErrorCode::VerificationFailed,
                                      "verification callback returned no verified signer");
    }

    AuthorizationInputs authorization;
    authorization.role = role.value;
    authorization.verified_signers = &verification.verified_signers;
    const StoredVariable& pk_variable = variables_[index_of(VariableRole::Pk)];
    const StoredVariable& kek_variable = variables_[index_of(VariableRole::Kek)];
    const StoredVariable& db_variable = variables_[index_of(VariableRole::Db)];
    authorization.pk_data = pk_variable.present ? ByteView(pk_variable.data) : ByteView();
    authorization.kek_data = kek_variable.present ? ByteView(kek_variable.data) : ByteView();
    authorization.db_data = db_variable.present ? ByteView(db_variable.data) : ByteView();
    authorization.allow_initial_pk_enrollment = allow_initial_pk_enrollment_;

    auto authorized = signer_is_authorized(authorization);
    if (!authorized.ok()) {
        return failure<AppliedUpdate>(authorized.status.code, authorized.status.message);
    }
    if (!authorized.value) {
        return failure<AppliedUpdate>(ErrorCode::AuthorizationDenied,
                                      "verified signer is not authorized for this variable");
    }

    StoredVariable& target = variables_[index_of(role.value)];
    target.present = true;
    target.timestamp = authentication.value.timestamp;
    target.data = resulting_data;

    AppliedUpdate applied;
    applied.role = role.value;
    applied.timestamp = authentication.value.timestamp;
    applied.data = std::move(resulting_data);
    applied.appended = append;
    return success(std::move(applied));
}

}  // namespace auth
}  // namespace uefi
