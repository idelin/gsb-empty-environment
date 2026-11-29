#include "axml_audit.hpp"

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <string>
#include <utility>
#include <vector>

namespace {

using axml_audit::AuditResult;
using axml_audit::IssueCode;

constexpr std::uint16_t kStringPoolType = 0x0001U;
constexpr std::uint16_t kXmlType = 0x0003U;
constexpr std::uint16_t kStartNamespace = 0x0100U;
constexpr std::uint16_t kEndNamespace = 0x0101U;
constexpr std::uint16_t kStartElement = 0x0102U;
constexpr std::uint16_t kEndElement = 0x0103U;
constexpr std::uint16_t kCdata = 0x0104U;
constexpr std::uint16_t kResourceMap = 0x0180U;
constexpr std::uint32_t kNoIndex = 0xFFFFFFFFU;
constexpr std::uint32_t kAndroidName = 0x01010003U;
constexpr std::uint32_t kAndroidDebuggable = 0x0101000FU;
constexpr std::uint32_t kAndroidExported = 0x01010010U;
constexpr std::uint32_t kAndroidAllowBackup = 0x01010280U;
constexpr std::uint8_t kTypeString = 0x03U;
constexpr std::uint8_t kTypeBoolean = 0x12U;

int failures = 0;

void check(bool condition, const char* expression, const char* test,
           int line) {
    if (!condition) {
        std::fprintf(stderr, "FAIL %s:%d: %s\n", test, line, expression);
        ++failures;
    }
}

#define CHECK(expression) check((expression), #expression, __func__, __LINE__)

void dump_issues(const AuditResult& result) {
    for (const auto& issue : result.issues) {
        std::fprintf(stderr, "  %s at %zu: %s\n",
                     axml_audit::to_string(issue.code), issue.offset,
                     issue.message.c_str());
    }
}

void expect_ok(const std::vector<std::uint8_t>& data, const char* test) {
    const AuditResult result = axml_audit::audit_android_manifest(data);
    if (!result.ok()) {
        std::fprintf(stderr, "FAIL %s: expected valid AXML\n", test);
        dump_issues(result);
        ++failures;
    }
}

void expect_issue(const std::vector<std::uint8_t>& data, IssueCode code,
                  const char* test) {
    const AuditResult result = axml_audit::audit_android_manifest(data);
    if (result.ok() || !result.has(code)) {
        std::fprintf(stderr, "FAIL %s: expected issue %s\n", test,
                     axml_audit::to_string(code));
        dump_issues(result);
        ++failures;
    }
}

void put_u16(std::vector<std::uint8_t>& bytes, std::size_t offset,
             std::uint16_t value) {
    bytes[offset] = static_cast<std::uint8_t>(value & 0xFFU);
    bytes[offset + 1U] =
        static_cast<std::uint8_t>((value >> 8U) & 0xFFU);
}

void put_u32(std::vector<std::uint8_t>& bytes, std::size_t offset,
             std::uint32_t value) {
    bytes[offset] = static_cast<std::uint8_t>(value & 0xFFU);
    bytes[offset + 1U] =
        static_cast<std::uint8_t>((value >> 8U) & 0xFFU);
    bytes[offset + 2U] =
        static_cast<std::uint8_t>((value >> 16U) & 0xFFU);
    bytes[offset + 3U] =
        static_cast<std::uint8_t>((value >> 24U) & 0xFFU);
}

std::uint32_t get_u32(const std::vector<std::uint8_t>& bytes,
                      std::size_t offset) {
    return static_cast<std::uint32_t>(bytes[offset]) |
           (static_cast<std::uint32_t>(bytes[offset + 1U]) << 8U) |
           (static_cast<std::uint32_t>(bytes[offset + 2U]) << 16U) |
           (static_cast<std::uint32_t>(bytes[offset + 3U]) << 24U);
}

void append_u16(std::vector<std::uint8_t>& bytes, std::uint16_t value) {
    bytes.push_back(static_cast<std::uint8_t>(value & 0xFFU));
    bytes.push_back(
        static_cast<std::uint8_t>((value >> 8U) & 0xFFU));
}

void append_u32(std::vector<std::uint8_t>& bytes, std::uint32_t value) {
    bytes.push_back(static_cast<std::uint8_t>(value & 0xFFU));
    bytes.push_back(
        static_cast<std::uint8_t>((value >> 8U) & 0xFFU));
    bytes.push_back(
        static_cast<std::uint8_t>((value >> 16U) & 0xFFU));
    bytes.push_back(
        static_cast<std::uint8_t>((value >> 24U) & 0xFFU));
}

std::size_t find_bytes(const std::vector<std::uint8_t>& haystack,
                       const std::string& needle) {
    if (needle.empty() || needle.size() > haystack.size()) {
        return std::string::npos;
    }
    for (std::size_t offset = 0U;
         offset <= haystack.size() - needle.size(); ++offset) {
        bool match = true;
        for (std::size_t index = 0U; index < needle.size(); ++index) {
            if (haystack[offset + index] !=
                static_cast<std::uint8_t>(needle[index])) {
                match = false;
                break;
            }
        }
        if (match) {
            return offset;
        }
    }
    return std::string::npos;
}

std::size_t find_chunk(const std::vector<std::uint8_t>& bytes,
                       std::uint16_t wanted_type, std::size_t start) {
    std::size_t offset = start;
    while (offset + 8U <= bytes.size()) {
        const std::uint16_t type =
            static_cast<std::uint16_t>(bytes[offset]) |
            static_cast<std::uint16_t>(
                static_cast<std::uint16_t>(bytes[offset + 1U]) << 8U);
        const std::uint32_t size = get_u32(bytes, offset + 4U);
        if (type == wanted_type) {
            return offset;
        }
        if (size < 8U) {
            return std::string::npos;
        }
        offset += static_cast<std::size_t>(size);
    }
    return std::string::npos;
}

std::vector<std::uint16_t> utf8_to_utf16(const std::string& text) {
    std::vector<std::uint16_t> output;
    std::size_t offset = 0U;
    while (offset < text.size()) {
        const std::uint8_t first =
            static_cast<std::uint8_t>(text[offset]);
        std::uint32_t code_point = 0U;
        std::size_t length = 0U;
        if (first < 0x80U) {
            code_point = first;
            length = 1U;
        } else if ((first & 0xE0U) == 0xC0U) {
            code_point = static_cast<std::uint32_t>(first & 0x1FU);
            length = 2U;
        } else if ((first & 0xF0U) == 0xE0U) {
            code_point = static_cast<std::uint32_t>(first & 0x0FU);
            length = 3U;
        } else {
            code_point = static_cast<std::uint32_t>(first & 0x07U);
            length = 4U;
        }
        for (std::size_t index = 1U; index < length; ++index) {
            code_point =
                (code_point << 6U) |
                static_cast<std::uint32_t>(
                    static_cast<std::uint8_t>(text[offset + index]) &
                    0x3FU);
        }
        offset += length;
        if (code_point <= 0xFFFFU) {
            output.push_back(static_cast<std::uint16_t>(code_point));
        } else {
            const std::uint32_t adjusted = code_point - 0x10000U;
            output.push_back(static_cast<std::uint16_t>(
                0xD800U + (adjusted >> 10U)));
            output.push_back(static_cast<std::uint16_t>(
                0xDC00U + (adjusted & 0x3FFU)));
        }
    }
    return output;
}

struct Options {
    bool utf8 = true;
    bool standard_headers = false;
    bool omit_root_end = false;
    bool hidden_after_root = false;
    bool duplicate_exported = false;
    bool boolean_conflict = false;
    bool spoof_debuggable = false;
    bool hidden_nested_permission = false;
    bool namespace_mismatch = false;
    bool hidden_extension = false;
    bool with_styles = false;
    bool bad_style_span = false;
};

struct AttributeRecord {
    std::uint32_t namespace_index = kNoIndex;
    std::uint32_t name_index = 0U;
    std::uint32_t raw_index = kNoIndex;
    std::uint8_t value_type = 0U;
    std::uint32_t value_data = 0U;
};

struct NodeRecord {
    std::uint16_t type = 0U;
    std::uint32_t namespace_index = kNoIndex;
    std::uint32_t name_index = kNoIndex;
    std::uint32_t data_index = kNoIndex;
    std::vector<AttributeRecord> attributes;
};

class Builder {
public:
    explicit Builder(Options options) : options_(options) {}

    std::vector<std::uint8_t> build() {
        const std::uint32_t android_prefix = intern("android");
        const std::uint32_t android_uri =
            intern("http://schemas.android.com/apk/res/android");
        const std::uint32_t manifest_name = intern("manifest");
        const std::uint32_t package_name = intern("package");
        const std::uint32_t package_value =
            intern("com.example.axml.audit");
        const std::uint32_t uses_permission_name =
            intern("uses-permission");
        const std::uint32_t android_name =
            intern("name", kAndroidName);
        const std::uint32_t camera_permission =
            intern("android.permission.CAMERA");
        const std::uint32_t application_name = intern("application");
        const std::uint32_t activity_name = intern("activity");
        const std::uint32_t activity_value =
            intern(".MainActivity");
        const std::uint32_t exported_name =
            intern("exported", kAndroidExported);
        const std::uint32_t false_value = intern("false");
        const std::uint32_t true_value = intern("true");
        const std::uint32_t allow_backup_name =
            intern("allowBackup", kAndroidAllowBackup);
        const std::uint32_t debug_name =
            options_.spoof_debuggable
                ? intern("innocent", kAndroidDebuggable)
                : intern("debuggable", kAndroidDebuggable);
        const std::uint32_t cdata_value =
            intern("audited-by-axml-audit");
        (void)intern("unused-\xE6\x9D\x83\xE9\x99\x90");

        std::vector<NodeRecord> nodes;

        NodeRecord start_namespace;
        start_namespace.type = kStartNamespace;
        start_namespace.namespace_index = android_prefix;
        start_namespace.name_index = android_uri;
        nodes.push_back(std::move(start_namespace));

        NodeRecord manifest;
        manifest.type = kStartElement;
        manifest.name_index = manifest_name;
        manifest.attributes.push_back(AttributeRecord{
            kNoIndex, package_name, package_value, kTypeString,
            package_value});
        nodes.push_back(std::move(manifest));

        NodeRecord permission;
        permission.type = kStartElement;
        permission.name_index = uses_permission_name;
        permission.attributes.push_back(AttributeRecord{
            android_uri, android_name, camera_permission, kTypeString,
            camera_permission});
        nodes.push_back(std::move(permission));

        NodeRecord permission_end;
        permission_end.type = kEndElement;
        permission_end.name_index = uses_permission_name;
        nodes.push_back(std::move(permission_end));

        NodeRecord application;
        application.type = kStartElement;
        application.name_index = application_name;
        application.attributes.push_back(AttributeRecord{
            android_uri, allow_backup_name, false_value, kTypeBoolean, 0U});
        application.attributes.push_back(AttributeRecord{
            android_uri, debug_name, true_value, kTypeBoolean, 1U});
        nodes.push_back(std::move(application));

        if (options_.hidden_nested_permission) {
            NodeRecord hidden_permission;
            hidden_permission.type = kStartElement;
            hidden_permission.name_index = uses_permission_name;
            hidden_permission.attributes.push_back(AttributeRecord{
                android_uri, android_name, camera_permission, kTypeString,
                camera_permission});
            nodes.push_back(std::move(hidden_permission));

            NodeRecord hidden_permission_end;
            hidden_permission_end.type = kEndElement;
            hidden_permission_end.name_index = uses_permission_name;
            nodes.push_back(std::move(hidden_permission_end));
        }

        NodeRecord activity;
        activity.type = kStartElement;
        activity.name_index = activity_name;
        activity.attributes.push_back(AttributeRecord{
            android_uri, android_name, activity_value, kTypeString,
            activity_value});
        activity.attributes.push_back(AttributeRecord{
            android_uri,
            exported_name,
            false_value,
            kTypeBoolean,
            options_.boolean_conflict ? 1U : 0U});
        if (options_.duplicate_exported) {
            activity.attributes.push_back(AttributeRecord{
                android_uri, exported_name, false_value, kTypeBoolean, 0U});
        }
        nodes.push_back(std::move(activity));

        NodeRecord cdata;
        cdata.type = kCdata;
        cdata.data_index = cdata_value;
        nodes.push_back(std::move(cdata));

        NodeRecord activity_end;
        activity_end.type = kEndElement;
        activity_end.name_index = activity_name;
        nodes.push_back(std::move(activity_end));

        NodeRecord application_end;
        application_end.type = kEndElement;
        application_end.name_index = application_name;
        nodes.push_back(std::move(application_end));

        if (!options_.omit_root_end) {
            NodeRecord manifest_end;
            manifest_end.type = kEndElement;
            manifest_end.name_index = manifest_name;
            nodes.push_back(std::move(manifest_end));
        }

        if (options_.hidden_after_root) {
            NodeRecord hidden_permission;
            hidden_permission.type = kStartElement;
            hidden_permission.name_index = uses_permission_name;
            hidden_permission.attributes.push_back(AttributeRecord{
                android_uri, android_name, camera_permission, kTypeString,
                camera_permission});
            nodes.push_back(std::move(hidden_permission));

            NodeRecord hidden_end;
            hidden_end.type = kEndElement;
            hidden_end.name_index = uses_permission_name;
            nodes.push_back(std::move(hidden_end));
        }

        NodeRecord end_namespace;
        end_namespace.type = kEndNamespace;
        end_namespace.namespace_index = android_prefix;
        end_namespace.name_index =
            options_.namespace_mismatch
                ? intern("http://schemas.android.com/apk/res/wrong")
                : android_uri;
        nodes.push_back(std::move(end_namespace));

        const std::vector<std::uint8_t> pool = build_string_pool();
        std::vector<std::uint8_t> body;
        body.insert(body.end(), pool.begin(), pool.end());

        std::vector<std::uint8_t> resource_map;
        append_u16(resource_map, kResourceMap);
        append_u16(resource_map, 8U);
        const std::size_t map_size = 8U + resource_ids_.size() * 4U;
        append_u32(resource_map, static_cast<std::uint32_t>(map_size));
        for (const std::uint32_t id : resource_ids_) {
            append_u32(resource_map, id);
        }
        body.insert(body.end(), resource_map.begin(), resource_map.end());

        for (const NodeRecord& node : nodes) {
            const std::vector<std::uint8_t> encoded = encode_node(node);
            body.insert(body.end(), encoded.begin(), encoded.end());
        }

        std::vector<std::uint8_t> output;
        append_u16(output, kXmlType);
        append_u16(output, 8U);
        append_u32(output,
                   static_cast<std::uint32_t>(8U + body.size()));
        output.insert(output.end(), body.begin(), body.end());
        return output;
    }

private:
    std::uint32_t intern(const std::string& value,
                         std::uint32_t resource_id = 0U) {
        for (std::size_t index = 0U; index < strings_.size(); ++index) {
            if (strings_[index] == value) {
                if (resource_id != 0U) {
                    resource_ids_[index] = resource_id;
                }
                return static_cast<std::uint32_t>(index);
            }
        }
        strings_.push_back(value);
        resource_ids_.push_back(resource_id);
        return static_cast<std::uint32_t>(strings_.size() - 1U);
    }

    static void encode_utf8_length(std::vector<std::uint8_t>& output,
                                   std::size_t length) {
        if (length <= 0x7FU) {
            output.push_back(static_cast<std::uint8_t>(length));
        } else {
            output.push_back(
                static_cast<std::uint8_t>(0x80U | (length >> 8U)));
            output.push_back(
                static_cast<std::uint8_t>(length & 0xFFU));
        }
    }

    std::vector<std::uint8_t> build_string_pool() const {
        std::vector<std::uint8_t> string_data;
        std::vector<std::uint32_t> offsets;
        offsets.reserve(strings_.size());
        for (const std::string& text : strings_) {
            const std::vector<std::uint16_t> utf16 = utf8_to_utf16(text);
            offsets.push_back(
                static_cast<std::uint32_t>(string_data.size()));
            if (options_.utf8) {
                encode_utf8_length(string_data, utf16.size());
                encode_utf8_length(string_data, text.size());
                string_data.insert(string_data.end(), text.begin(),
                                   text.end());
                string_data.push_back(0U);
            } else {
                if (utf16.size() > 0x7FFFU) {
                    append_u16(
                        string_data,
                        static_cast<std::uint16_t>(
                            0x8000U |
                            ((utf16.size() >> 16U) & 0x7FFFU)));
                    append_u16(
                        string_data,
                        static_cast<std::uint16_t>(
                            utf16.size() & 0xFFFFU));
                } else {
                    append_u16(
                        string_data,
                        static_cast<std::uint16_t>(utf16.size()));
                }
                for (const std::uint16_t unit : utf16) {
                    append_u16(string_data, unit);
                }
                append_u16(string_data, 0U);
            }
        }

        constexpr std::size_t kHeaderSize = 28U;
        const std::size_t style_offset_bytes =
            options_.with_styles ? 4U : 0U;
        const std::size_t strings_start =
            kHeaderSize + offsets.size() * 4U + style_offset_bytes;
        const std::size_t styles_start_unpadded =
            strings_start + string_data.size();
        const std::size_t styles_start =
            (styles_start_unpadded + 3U) & ~std::size_t{3U};
        while (strings_start + string_data.size() < styles_start) {
            string_data.push_back(0U);
        }
        const std::size_t style_data_size =
            options_.with_styles ? (options_.bad_style_span ? 4U : 16U) : 0U;
        const std::size_t total = styles_start + style_data_size;

        std::vector<std::uint8_t> output;
        append_u16(output, kStringPoolType);
        append_u16(output, static_cast<std::uint16_t>(kHeaderSize));
        append_u32(output, static_cast<std::uint32_t>(total));
        append_u32(output,
                   static_cast<std::uint32_t>(offsets.size()));
        append_u32(output, options_.with_styles ? 1U : 0U);
        append_u32(output, options_.utf8 ? (1U << 8U) : 0U);
        append_u32(output, static_cast<std::uint32_t>(strings_start));
        append_u32(
            output,
            options_.with_styles
                ? static_cast<std::uint32_t>(styles_start)
                : 0U);
        for (const std::uint32_t offset : offsets) {
            append_u32(output, offset);
        }
        if (options_.with_styles) {
            append_u32(output, options_.bad_style_span
                                   ? 0xFFFFFF00U
                                   : 0U);
        }
        output.insert(output.end(), string_data.begin(), string_data.end());
        if (options_.with_styles) {
            if (options_.bad_style_span) {
                append_u32(output, kNoIndex);
            } else {
                append_u32(output, 0U);
                append_u32(output, 0U);
                append_u32(output, 0U);
                append_u32(output, kNoIndex);
            }
        }
        return output;
    }

    std::vector<std::uint8_t> encode_node(const NodeRecord& node) const {
        if (node.type == kStartNamespace || node.type == kEndNamespace) {
            const std::size_t header_size =
                options_.standard_headers ? 24U : 16U;
            std::vector<std::uint8_t> output(24U, 0U);
            put_u16(output, 0U, node.type);
            put_u16(output, 2U,
                    static_cast<std::uint16_t>(header_size));
            put_u32(output, 4U, 24U);
            put_u32(output, 16U, node.namespace_index);
            put_u32(output, 20U, node.name_index);
            return output;
        }

        if (node.type == kCdata) {
            const std::size_t header_size =
                options_.standard_headers ? 20U : 16U;
            std::vector<std::uint8_t> output(20U, 0U);
            put_u16(output, 0U, node.type);
            put_u16(output, 2U,
                    static_cast<std::uint16_t>(header_size));
            put_u32(output, 4U, 20U);
            put_u32(output, 16U, node.data_index);
            return output;
        }

        if (node.type == kEndElement) {
            const std::size_t header_size =
                options_.standard_headers ? 24U : 16U;
            std::vector<std::uint8_t> output(24U, 0U);
            put_u16(output, 0U, node.type);
            put_u16(output, 2U,
                    static_cast<std::uint16_t>(header_size));
            put_u32(output, 4U, 24U);
            put_u32(output, 16U, node.namespace_index);
            put_u32(output, 20U, node.name_index);
            return output;
        }

        const std::size_t attribute_start =
            options_.hidden_extension ? 40U : 20U;
        const std::size_t attributes_offset = 16U + attribute_start;
        const std::size_t header_size =
            options_.hidden_extension
                ? 56U
                : (options_.standard_headers ? 36U : 16U);
        const std::size_t chunk_size =
            attributes_offset + node.attributes.size() * 20U;
        std::vector<std::uint8_t> output(chunk_size, 0U);
        put_u16(output, 0U, node.type);
        put_u16(output, 2U,
                static_cast<std::uint16_t>(header_size));
        put_u32(output, 4U, static_cast<std::uint32_t>(chunk_size));
        put_u32(output, 16U, node.namespace_index);
        put_u32(output, 20U, node.name_index);
        put_u16(output, 24U,
                static_cast<std::uint16_t>(attribute_start));
        put_u16(output, 26U, 20U);
        put_u16(output, 28U,
                static_cast<std::uint16_t>(node.attributes.size()));
        put_u16(output, 30U, 0U);
        put_u16(output, 32U, 0U);
        put_u16(output, 34U, 0U);
        if (options_.hidden_extension) {
            const std::string marker = "uses-permission";
            for (std::size_t index = 0U;
                 index < marker.size() && 36U + index < 56U; ++index) {
                output[36U + index] =
                    static_cast<std::uint8_t>(marker[index]);
            }
        }
        for (std::size_t index = 0U; index < node.attributes.size();
             ++index) {
            const AttributeRecord& attribute = node.attributes[index];
            const std::size_t offset = attributes_offset + index * 20U;
            put_u32(output, offset, attribute.namespace_index);
            put_u32(output, offset + 4U, attribute.name_index);
            put_u32(output, offset + 8U, attribute.raw_index);
            put_u16(output, offset + 12U, 8U);
            output[offset + 14U] = 0U;
            output[offset + 15U] = attribute.value_type;
            put_u32(output, offset + 16U, attribute.value_data);
        }
        return output;
    }

    Options options_;
    std::vector<std::string> strings_;
    std::vector<std::uint32_t> resource_ids_;
};

std::vector<std::uint8_t> build(Options options = Options{}) {
    Builder builder(options);
    return builder.build();
}

void test_valid_utf8() {
    const auto data = build();
    expect_ok(data, "valid UTF-8 manifest");
    const AuditResult result = axml_audit::audit_android_manifest(data);
    CHECK(result.permissions.size() == 1U);
    CHECK(!result.permissions.empty() &&
          result.permissions.front() == "android.permission.CAMERA");
    CHECK(!result.elements.empty());
}

void test_valid_utf16() {
    Options options;
    options.utf8 = false;
    const auto data = build(options);
    expect_ok(data, "valid UTF-16LE manifest");
    const AuditResult result = axml_audit::audit_android_manifest(data);
    CHECK(result.permissions.size() == 1U);
}

void test_nonstandard_node_headers_rejected() {
    Options options;
    options.standard_headers = true;
    expect_issue(build(options), IssueCode::xml_node_header_size_invalid,
                 "nonstandard XML node headerSize");
}

void test_valid_style_span() {
    Options options;
    options.with_styles = true;
    expect_ok(build(options), "valid style span table");
}

void test_style_span_out_of_bounds() {
    Options options;
    options.with_styles = true;
    options.bad_style_span = true;
    expect_issue(build(options), IssueCode::style_span_out_of_bounds,
                 "style span offset outside pool");
}

void test_overlay_rejected() {
    auto data = build();
    data.push_back(0xA5U);
    expect_issue(data, IssueCode::top_level_size_mismatch, "overlay byte");
}

void test_chunk_size_wrap_rejected() {
    auto data = build();
    const std::size_t pool = find_chunk(data, kStringPoolType, 8U);
    CHECK(pool != std::string::npos);
    put_u32(data, pool + 4U, 0xFFFFFFF0U);
    expect_issue(data, IssueCode::chunk_layout_mismatch,
                 "child size wraps past parent");
}

void test_truncated_input_rejected() {
    auto data = build();
    data.resize(data.size() - 8U);
    expect_issue(data, IssueCode::top_level_size_mismatch,
                 "truncated input");
}

void test_string_offset_out_of_bounds() {
    auto data = build();
    const std::size_t pool = find_chunk(data, kStringPoolType, 8U);
    CHECK(pool != std::string::npos);
    put_u32(data, pool + 28U, 0xFFFFFF00U);
    expect_issue(data, IssueCode::string_pool_offset_invalid,
                 "string offset outside pool");
}

void test_missing_string_nul() {
    auto data = build();
    const std::string needle = "android.permission.CAMERA";
    const std::size_t position = find_bytes(data, needle);
    CHECK(position != std::string::npos);
    data[position + needle.size()] = static_cast<std::uint8_t>('X');
    expect_issue(data, IssueCode::string_pool_missing_nul,
                 "string missing NUL");
}

void test_unclosed_element() {
    Options options;
    options.omit_root_end = true;
    expect_issue(build(options), IssueCode::xml_unclosed_element,
                 "unclosed root element");
}

void test_hidden_node_after_root() {
    Options options;
    options.hidden_after_root = true;
    expect_issue(build(options), IssueCode::xml_multiple_roots,
                 "second root hidden after root close");
}

void test_duplicate_exported() {
    Options options;
    options.duplicate_exported = true;
    expect_issue(build(options), IssueCode::duplicate_attribute_name,
                 "duplicate exported attribute");
}

void test_raw_typed_boolean_conflict() {
    Options options;
    options.boolean_conflict = true;
    expect_issue(build(options), IssueCode::attribute_value_conflict,
                 "raw false typed true");
}

void test_resource_id_name_spoof() {
    Options options;
    options.spoof_debuggable = true;
    expect_issue(build(options), IssueCode::resource_id_name_mismatch,
                 "harmless name bound to debuggable ID");
}

void test_hidden_nested_permission() {
    Options options;
    options.hidden_nested_permission = true;
    expect_issue(build(options), IssueCode::hidden_permission,
                 "uses-permission nested below manifest");
}

void test_hidden_extension_header() {
    Options options;
    options.hidden_extension = true;
    expect_issue(build(options), IssueCode::extension_header_nonzero,
                 "hidden text in XML node extension header");
}

void test_namespace_mismatch() {
    Options options;
    options.namespace_mismatch = true;
    expect_issue(build(options), IssueCode::xml_namespace_mismatch,
                 "END_NAMESPACE mismatch");
}

void test_attribute_count_overflow() {
    auto data = build();
    const std::size_t start = find_chunk(data, kStartElement, 8U);
    CHECK(start != std::string::npos);
    put_u16(data, start + 28U, 0xFFFFU);
    expect_issue(data, IssueCode::xml_attribute_table_out_of_bounds,
                 "attribute table overflow");
}

void test_null_input() {
    const AuditResult result =
        axml_audit::audit_android_manifest(nullptr, 0U);
    CHECK(result.has(IssueCode::input_too_small));
}

}  // namespace

int main() {
    test_valid_utf8();
    test_valid_utf16();
    test_nonstandard_node_headers_rejected();
    test_valid_style_span();
    test_style_span_out_of_bounds();
    test_overlay_rejected();
    test_chunk_size_wrap_rejected();
    test_truncated_input_rejected();
    test_string_offset_out_of_bounds();
    test_missing_string_nul();
    test_unclosed_element();
    test_hidden_node_after_root();
    test_duplicate_exported();
    test_raw_typed_boolean_conflict();
    test_resource_id_name_spoof();
    test_hidden_nested_permission();
    test_hidden_extension_header();
    test_namespace_mismatch();
    test_attribute_count_overflow();
    test_null_input();

    if (failures != 0) {
        std::fprintf(stderr, "%d test(s) failed\n", failures);
        return 1;
    }
    std::printf("all AXML audit tests passed\n");
    return 0;
}
