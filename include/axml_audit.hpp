#ifndef AXML_AUDIT_HPP
#define AXML_AUDIT_HPP

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace axml_audit {

// Resource IDs used by the Android framework.  They are deliberately kept in
// the public header so callers can correlate findings with their own policy.
inline constexpr std::uint32_t kAndroidAttrName = 0x01010003U;
inline constexpr std::uint32_t kAndroidAttrDebuggable = 0x0101000FU;
inline constexpr std::uint32_t kAndroidAttrExported = 0x01010010U;
inline constexpr std::uint32_t kAndroidAttrAllowBackup = 0x01010280U;

enum class IssueCode {
    input_too_small,
    top_level_type_mismatch,
    top_level_header_size_mismatch,
    top_level_size_mismatch,
    chunk_header_truncated,
    chunk_header_size_invalid,
    chunk_size_invalid,
    chunk_alignment_invalid,
    chunk_arithmetic_overflow,
    chunk_layout_mismatch,
    unknown_chunk_type,
    duplicate_string_pool,
    missing_string_pool,
    string_pool_header_size_invalid,
    string_pool_table_out_of_bounds,
    string_pool_offset_invalid,
    string_pool_missing_nul,
    string_pool_invalid_utf8,
    string_pool_invalid_utf16,
    style_span_out_of_bounds,
    resource_map_invalid,
    resource_map_before_string_pool,
    resource_map_after_xml_nodes,
    resource_map_too_large,
    xml_node_header_size_invalid,
    xml_node_extension_invalid,
    xml_attribute_table_out_of_bounds,
    xml_attribute_size_invalid,
    xml_attribute_value_invalid,
    xml_string_index_invalid,
    xml_namespace_underflow,
    xml_namespace_mismatch,
    xml_element_underflow,
    xml_element_mismatch,
    xml_unclosed_element,
    xml_unclosed_namespace,
    xml_multiple_roots,
    xml_cdata_outside_element,
    root_not_manifest,
    missing_root,
    duplicate_attribute_name,
    duplicate_resource_id,
    attribute_value_conflict,
    resource_id_name_mismatch,
    hidden_permission,
    missing_permission_name,
    extension_header_nonzero,

    // Upper-case aliases for policy code that matches the terminology used in
    // manifest view-confusion advisories.
    ATTRIBUTE_VALUE_CONFLICT = attribute_value_conflict,
    RESOURCE_ID_NAME_MISMATCH = resource_id_name_mismatch,
    DUPLICATE_ATTRIBUTE_NAME = duplicate_attribute_name,
    DUPLICATE_RESOURCE_ID = duplicate_resource_id,
    HIDDEN_PERMISSION = hidden_permission,
    MULTIPLE_ROOTS = xml_multiple_roots
};

struct Issue {
    IssueCode code;
    std::size_t offset;
    std::string message;
};

struct AttributeView {
    std::string namespace_uri;
    std::string name;
    std::string raw_value;
    std::uint32_t resource_id;
    std::uint8_t value_type;
    std::uint32_t value_data;
};

struct ElementView {
    std::string namespace_uri;
    std::string name;
    std::vector<AttributeView> attributes;
};

struct AuditResult {
    std::vector<Issue> issues;
    std::vector<std::string> permissions;
    std::vector<ElementView> elements;

    [[nodiscard]] bool ok() const noexcept { return issues.empty(); }
    [[nodiscard]] bool has(IssueCode code) const noexcept;
};

[[nodiscard]] const char* to_string(IssueCode code) noexcept;

// Audit a complete Android binary XML document.  The function never trusts
// offsets, counts or lengths encoded in the input and performs no allocation
// proportional to an untrusted count until that count has been bounds checked.
[[nodiscard]] AuditResult audit_android_manifest(
    const std::uint8_t* data, std::size_t size);

[[nodiscard]] AuditResult audit_android_manifest(
    const std::vector<std::uint8_t>& data);

}  // namespace axml_audit

#endif  // AXML_AUDIT_HPP
