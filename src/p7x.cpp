#include "internal.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <limits>
#include <memory>

namespace msixaudit {
namespace detail {

namespace {

constexpr std::uint8_t kClassUniversal = 0U;
constexpr std::uint8_t kClassContext = 2U;
constexpr std::uint8_t kTagInteger = 2U;
constexpr std::uint8_t kTagOctetString = 4U;
constexpr std::uint8_t kTagObjectIdentifier = 6U;
constexpr std::uint8_t kTagSequence = 16U;
constexpr std::uint8_t kTagSet = 17U;
constexpr std::uint8_t kTagUtf8String = 12U;
constexpr std::uint8_t kTagPrintableString = 19U;
constexpr std::uint8_t kTagIa5String = 22U;
constexpr std::uint8_t kTagBmpString = 30U;

struct DerNode {
    const std::uint8_t* base = nullptr;
    std::size_t size = 0;
    std::size_t header_offset = 0;
    std::size_t content_offset = 0;
    std::size_t content_length = 0;
    std::size_t end_offset = 0;
    std::uint8_t tag_class = 0;
    bool constructed = false;
    std::uint32_t tag = 0;
    std::vector<DerNode> children;

    ByteView content() const {
        return ByteView(base + content_offset, content_length);
    }
    ByteView encoded() const {
        return ByteView(base + header_offset, end_offset - header_offset);
    }
};

bool parse_der_node(const std::uint8_t* base, std::size_t size, std::size_t offset,
                    DerNode& node, unsigned depth, std::string& error) {
    if (depth > 48U) {
        error = "DER nesting depth exceeded";
        return false;
    }
    if (offset >= size) {
        error = "truncated DER tag";
        return false;
    }
    const std::size_t start = offset;
    const std::uint8_t first = base[offset++];
    node.base = base;
    node.size = size;
    node.header_offset = start;
    node.tag_class = static_cast<std::uint8_t>((first >> 6U) & 0x03U);
    node.constructed = (first & 0x20U) != 0U;
    node.tag = static_cast<std::uint32_t>(first & 0x1FU);
    if (node.tag == 0x1FU) {
        error = "high-tag-number DER form is not supported";
        return false;
    }
    if (offset >= size) {
        error = "truncated DER length";
        return false;
    }

    const std::uint8_t length_first = base[offset++];
    std::size_t length = 0;
    if ((length_first & 0x80U) == 0U) {
        length = length_first;
    } else {
        const unsigned count = static_cast<unsigned>(length_first & 0x7FU);
        if (count == 0U) {
            error = "indefinite DER length is forbidden";
            return false;
        }
        if (count > 8U || count > size - offset) {
            error = "invalid DER long-form length";
            return false;
        }
        if (base[offset] == 0U) {
            error = "non-minimal DER length";
            return false;
        }
        for (unsigned index = 0; index < count; ++index) {
            if (length > (std::numeric_limits<std::size_t>::max() >> 8U)) {
                error = "DER length overflow";
                return false;
            }
            length = (length << 8U) | static_cast<std::size_t>(base[offset++]);
        }
        if (length < 128U) {
            error = "non-minimal DER long-form length";
            return false;
        }
    }
    if (length > size - offset) {
        error = "DER length exceeds input";
        return false;
    }
    node.content_offset = offset;
    node.content_length = length;
    node.end_offset = offset + length;

    if (node.constructed) {
        std::size_t child_offset = node.content_offset;
        while (child_offset < node.end_offset) {
            DerNode child;
            if (!parse_der_node(base, size, child_offset, child, depth + 1U, error)) {
                return false;
            }
            if (child.end_offset <= child_offset ||
                child.end_offset > node.end_offset) {
                error = "DER child exceeds parent";
                return false;
            }
            node.children.push_back(std::move(child));
            child_offset = node.children.back().end_offset;
        }
    }
    return true;
}

bool is_tag(const DerNode& node, std::uint8_t tag_class, std::uint32_t tag) {
    return node.tag_class == tag_class && node.tag == tag;
}

bool decode_oid(const DerNode& node, std::string& output) {
    if (!is_tag(node, kClassUniversal, kTagObjectIdentifier) || node.constructed ||
        node.content_length == 0U) {
        return false;
    }
    const ByteView data = node.content();
    std::uint64_t value = 0;
    bool first = true;
    output.clear();
    for (std::size_t index = 0; index < data.size; ++index) {
        const std::uint8_t byte = data.data[index];
        if (value > (std::numeric_limits<std::uint64_t>::max() >> 7U)) {
            return false;
        }
        value = (value << 7U) | static_cast<std::uint64_t>(byte & 0x7FU);
        if ((byte & 0x80U) != 0U) {
            if (index + 1U == data.size) {
                return false;
            }
            continue;
        }
        if (first) {
            const std::uint64_t arc = value < 40U ? 0U : (value < 80U ? 1U : 2U);
            output += std::to_string(arc);
            output.push_back('.');
            output += std::to_string(value - arc * 40U);
            first = false;
        } else {
            output.push_back('.');
            output += std::to_string(value);
        }
        value = 0;
    }
    return !first;
}

bool extract_octet_string(const DerNode& node, std::vector<std::uint8_t>& output) {
    if (!is_tag(node, kClassUniversal, kTagOctetString)) {
        return false;
    }
    if (!node.constructed) {
        output.insert(output.end(), node.content().begin(), node.content().end());
        return true;
    }
    for (const DerNode& child : node.children) {
        if (!extract_octet_string(child, output)) {
            return false;
        }
    }
    return true;
}

bool parse_signed_data(const DerNode& content_info, P7xInfo& out,
                       std::string& error) {
    if (!is_tag(content_info, kClassUniversal, kTagSequence) ||
        content_info.children.size() < 2U) {
        error = "ContentInfo is not a SEQUENCE";
        return false;
    }
    std::string oid;
    if (!decode_oid(content_info.children[0], oid) ||
        oid != "1.2.840.113549.1.7.2") {
        error = "ContentInfo is not PKCS#7 SignedData";
        return false;
    }
    const DerNode& wrapper = content_info.children[1];
    if (!is_tag(wrapper, kClassContext, 0U) || !wrapper.constructed ||
        wrapper.children.size() != 1U) {
        error = "SignedData wrapper is malformed";
        return false;
    }
    const DerNode& signed_data = wrapper.children[0];
    if (!is_tag(signed_data, kClassUniversal, kTagSequence) ||
        signed_data.children.size() < 4U) {
        error = "SignedData is malformed";
        return false;
    }
    if (!is_tag(signed_data.children[0], kClassUniversal, kTagInteger)) {
        error = "SignedData version is missing";
        return false;
    }

    const DerNode* encapsulated = nullptr;
    const DerNode* signer_infos = nullptr;
    const DerNode* certificates = nullptr;
    for (std::size_t index = 2U; index < signed_data.children.size(); ++index) {
        const DerNode& child = signed_data.children[index];
        if (is_tag(child, kClassUniversal, kTagSequence) && encapsulated == nullptr &&
            index == 2U) {
            encapsulated = &child;
        }
        if (is_tag(child, kClassContext, 0U) && child.constructed &&
            certificates == nullptr) {
            certificates = &child;
        }
        if (is_tag(child, kClassUniversal, kTagSet)) {
            signer_infos = &child;
        }
    }
    if (encapsulated == nullptr || signer_infos == nullptr ||
        signer_infos->children.empty()) {
        error = "SignedData lacks encapsulated content or signer information";
        return false;
    }

    const DerNode& encap = *encapsulated;
    if (encap.children.size() < 2U) {
        error = "EncapsulatedContentInfo is malformed";
        return false;
    }
    std::string content_type_oid;
    if (!decode_oid(encap.children[0], content_type_oid)) {
        error = "EncapsulatedContentInfo content type is not an OID";
        return false;
    }
    const DerNode& econtent_wrapper = encap.children[1];
    if (!is_tag(econtent_wrapper, kClassContext, 0U) ||
        !econtent_wrapper.constructed || econtent_wrapper.children.size() != 1U) {
        error = "SignedData has no encapsulated content";
        return false;
    }
    std::vector<std::uint8_t> signed_content;
    if (!extract_octet_string(econtent_wrapper.children[0], signed_content) ||
        signed_content.empty()) {
        error = "encapsulated content is not an OCTET STRING";
        return false;
    }
    out.signed_content_storage = std::move(signed_content);
    out.view.signed_content_der = ByteView(out.signed_content_storage.data(),
                                           out.signed_content_storage.size());

    const DerNode& signer_info = signer_infos->children[0];
    if (!is_tag(signer_info, kClassUniversal, kTagSequence) ||
        signer_info.children.size() < 5U) {
        error = "SignerInfo is malformed";
        return false;
    }
    std::size_t signer_index = 3U;
    if (signer_index < signer_info.children.size() &&
        is_tag(signer_info.children[signer_index], kClassContext, 0U)) {
        ++signer_index;
    }
    if (signer_index + 2U > signer_info.children.size()) {
        error = "SignerInfo signature is missing";
        return false;
    }
    if (!is_tag(signer_info.children[signer_index], kClassUniversal, kTagSequence)) {
        error = "SignerInfo signature algorithm is missing";
        return false;
    }
    ++signer_index;
    if (!is_tag(signer_info.children[signer_index], kClassUniversal,
                kTagOctetString) ||
        signer_info.children[signer_index].constructed) {
        error = "SignerInfo signature value is missing";
        return false;
    }
    out.view.signature_value = signer_info.children[signer_index].content();

    if (certificates != nullptr && !certificates->children.empty()) {
        out.view.signer_certificate = certificates->children[0].encoded();
    }

    DerNode signed_root;
    std::string der_error;
    const ByteView signed_content_view(out.signed_content_storage.data(),
                                       out.signed_content_storage.size());
    if (!parse_der_node(signed_content_view.data, signed_content_view.size, 0U,
                        signed_root, 0U, der_error) ||
        signed_root.end_offset != signed_content_view.size) {
        error = "SpcIndirectDataContent is not valid DER";
        return false;
    }

    struct TokenHit {
        const DerNode* node = nullptr;
        std::size_t offset = 0;
        std::vector<const DerNode*> ancestors;
    };

    static constexpr std::array<const char*, 4> kTokens = {
        "AXPC", "AXCD", "AXCT", "AXBM",
    };
    std::array<std::vector<TokenHit>, 4> hits;

    const auto decode_utf16 = [](const ByteView content,
                                 bool little_endian) -> std::string {
        std::string text;
        if (content.size % 2U != 0U) {
            return text;
        }
        for (std::size_t index = 0; index < content.size; index += 2U) {
            const std::uint16_t first = content.data[index];
            const std::uint16_t second = content.data[index + 1U];
            const std::uint16_t code =
                little_endian
                    ? static_cast<std::uint16_t>(first |
                                                 static_cast<std::uint16_t>(second << 8U))
                    : static_cast<std::uint16_t>(
                          static_cast<std::uint16_t>(first << 8U) | second);
            text.push_back(code < 128U ? static_cast<char>(code) : '?');
        }
        return text;
    };

    std::vector<std::unique_ptr<DerNode>> nested_roots;
    std::vector<const DerNode*> path;
    const auto visit = [&](const auto& self, const DerNode& node) -> void {
        path.push_back(&node);
        bool scanned_text = false;
        if (!node.constructed &&
            is_tag(node, kClassUniversal, kTagOctetString)) {
            DerNode nested;
            std::string nested_error;
            if (nested_roots.size() < 64U &&
                parse_der_node(node.content().data, node.content_length, 0U, nested, 0U,
                               nested_error) &&
                nested.end_offset == node.content_length && !nested.children.empty()) {
                nested_roots.push_back(std::make_unique<DerNode>(std::move(nested)));
                scanned_text = true;
            }
        }
        if (!scanned_text && !node.constructed &&
            (is_tag(node, kClassUniversal, kTagUtf8String) ||
             is_tag(node, kClassUniversal, kTagPrintableString) ||
             is_tag(node, kClassUniversal, kTagIa5String) ||
             is_tag(node, kClassUniversal, kTagOctetString) ||
             is_tag(node, kClassUniversal, kTagBmpString))) {
            std::vector<std::string> texts;
            const ByteView content = node.content();
            if (is_tag(node, kClassUniversal, kTagBmpString)) {
                texts.push_back(decode_utf16(content, false));
                texts.push_back(decode_utf16(content, true));
            } else {
                texts.push_back(
                    std::string(reinterpret_cast<const char*>(content.data),
                                content.size));
                if (is_tag(node, kClassUniversal, kTagOctetString) ||
                    is_tag(node, kClassUniversal, kTagUtf8String)) {
                    texts.push_back(decode_utf16(content, false));
                    texts.push_back(decode_utf16(content, true));
                }
            }
            for (std::size_t token_index = 0; token_index < kTokens.size();
                 ++token_index) {
                for (const std::string& text : texts) {
                    std::size_t search = 0;
                    while (search + 4U <= text.size()) {
                        const std::size_t found =
                            text.find(kTokens[token_index], search);
                        if (found == std::string::npos) {
                            break;
                        }
                        TokenHit hit;
                        hit.node = &node;
                        hit.offset = node.content_offset + found;
                        hit.ancestors = path;
                        hits[token_index].push_back(std::move(hit));
                        search = found + 1U;
                    }
                }
            }
        }
        for (const DerNode& child : node.children) {
            self(self, child);
        }
        path.pop_back();
    };
    visit(visit, signed_root);
    for (std::size_t index = 0; index < nested_roots.size(); ++index) {
        visit(visit, *nested_roots[index]);
    }

    const auto collect_digests = [](const auto& self, const DerNode& node,
                                    std::vector<const DerNode*>& output) -> void {
        if (!node.constructed && is_tag(node, kClassUniversal, kTagOctetString) &&
            node.content_length == 32U) {
            output.push_back(&node);
        }
        for (const DerNode& child : node.children) {
            self(self, child, output);
        }
    };

    std::array<bool, 4> assigned{};
    std::vector<const DerNode*> used_digests;
    const std::array<std::string, 4> names = {"AXPC", "AXCD", "AXCT", "AXBM"};
    for (std::size_t token_index = 0; token_index < hits.size(); ++token_index) {
        if (hits[token_index].size() != 1U) {
            error = "signature must contain exactly one " + names[token_index] +
                    " digest binding";
            return false;
        }
        const TokenHit& hit = hits[token_index][0];
        const DerNode* chosen = nullptr;
        std::size_t chosen_distance = std::numeric_limits<std::size_t>::max();
        for (std::size_t depth = hit.ancestors.size(); depth > 0U; --depth) {
            std::vector<const DerNode*> candidates;
            collect_digests(collect_digests, *hit.ancestors[depth - 1U], candidates);
            const DerNode* nearest = nullptr;
            std::size_t nearest_distance = std::numeric_limits<std::size_t>::max();
            for (const DerNode* candidate : candidates) {
                if (std::find(used_digests.begin(), used_digests.end(), candidate) !=
                    used_digests.end()) {
                    continue;
                }
                const std::size_t distance =
                    candidate->content_offset > hit.offset
                        ? candidate->content_offset - hit.offset
                        : hit.offset - candidate->content_offset;
                if (distance < nearest_distance) {
                    nearest = candidate;
                    nearest_distance = distance;
                }
            }
            if (nearest != nullptr) {
                chosen = nearest;
                chosen_distance = nearest_distance;
                break;
            }
        }
        (void)chosen_distance;
        if (chosen == nullptr) {
            error = "no 32-byte SHA-256 digest found for " + names[token_index];
            return false;
        }
        const ByteView digest = chosen->content();
        P7xDigestBinding& binding =
            token_index == 0U ? out.axpc
                              : (token_index == 1U ? out.axcd
                                                   : (token_index == 2U ? out.axct
                                                                        : out.axbm));
        std::memcpy(binding.value.data(), digest.data, 32U);
        binding.present = true;
        assigned[token_index] = true;
        used_digests.push_back(chosen);
    }
    for (bool value : assigned) {
        if (!value) {
            error = "missing APPX SIP digest binding";
            return false;
        }
    }
    return true;
}

}  // namespace

bool parse_p7x(ByteView p7x, P7xInfo& out, std::string& error) {
    out = P7xInfo{};
    out.view.p7x = p7x;
    if (p7x.size < 6U) {
        error = "AppxSignature.p7x is too small";
        return false;
    }
    const std::uint8_t magic[4] = {0x50U, 0x4BU, 0x43U, 0x58U};
    for (std::size_t index = 0; index < 4U; ++index) {
        if (p7x.data[index] != magic[index]) {
            error = "AppxSignature.p7x PKCX magic is invalid";
            return false;
        }
    }
    const ByteView der(p7x.data + 4U, p7x.size - 4U);
    out.view.content_info_der = der;

    DerNode root;
    if (!parse_der_node(der.data, der.size, 0U, root, 0U, error)) {
        return false;
    }
    if (root.end_offset != der.size) {
        error = "trailing bytes after PKCS#7 ContentInfo";
        return false;
    }
    return parse_signed_data(root, out, error);
}

}  // namespace detail
}  // namespace msixaudit
