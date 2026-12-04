#pragma once

#include "byte_reader.hpp"
#include "gsb/java_serialization.hpp"
#include "model.hpp"

namespace gsb::jser::detail {

class StreamParser {
public:
    StreamParser(const std::uint8_t* data, std::size_t size, AuditConfig config);

    StreamModel parse();

private:
    struct DepthGuard {
        StreamParser& parser;
        bool entered = false;
        explicit DepthGuard(StreamParser& owner);
        ~DepthGuard();
        DepthGuard(const DepthGuard&) = delete;
        DepthGuard& operator=(const DepthGuard&) = delete;
    };

    void add_issue(FindingCode code, FindingSeverity severity, std::size_t offset,
                   std::string message, std::string detail = {});
    void report_reader_failure();
    bool enter_depth();
    void leave_depth();

    std::uint64_t add_node(NodeKind kind, std::size_t offset);
    std::uint32_t assign_handle(std::uint64_t node_id, NodeKind kind, std::size_t offset);
    void add_edge(std::uint64_t source, std::uint64_t target, std::size_t offset,
                  EdgeKind kind, std::string field, std::uint32_t wire_handle = 0);

    bool parse_header();
    void parse_top_level();
    std::uint64_t parse_current_value(std::uint64_t source, std::string field);
    std::uint64_t parse_value_tag(std::size_t offset, std::uint8_t tag,
                                   std::uint64_t source, std::string field);

    std::uint64_t parse_class_descriptor_at(ReferenceContext context);
    std::uint64_t parse_class_descriptor_tag(std::size_t offset, std::uint8_t tag,
                                              ReferenceContext context);
    std::uint64_t parse_optional_super_descriptor(std::size_t& super_offset);
    std::uint64_t parse_normal_class_descriptor(std::size_t offset);
    std::uint64_t parse_proxy_class_descriptor(std::size_t offset);
    void parse_class_descriptor_info(std::uint64_t node_id);
    FieldDescriptor parse_field_descriptor(std::uint64_t owner_id);
    std::string parse_type_class_name(std::uint64_t owner_id, std::size_t& type_offset);
    void parse_class_annotation(std::uint64_t owner);
    void parse_block_contents(std::uint64_t owner, const std::string& context,
                              std::size_t start_offset);
    void skip_block_data(std::size_t offset, bool long_form);

    std::uint64_t parse_object(std::size_t offset, std::uint64_t source, std::string field);
    std::uint64_t parse_array(std::size_t offset, std::uint64_t source, std::string field);
    std::uint64_t parse_string(std::size_t offset, bool long_form,
                                std::uint64_t source, std::string field);
    std::uint64_t parse_class_value(std::size_t offset, std::uint64_t source,
                                    std::string field);
    std::uint64_t parse_enum(std::size_t offset, std::uint64_t source, std::string field);

    void parse_object_data(std::uint64_t object_id);
    void parse_array_data(std::uint64_t array_id, std::uint64_t length, char component);
    void parse_declared_field_chain(std::uint64_t owner, std::uint64_t descriptor_id);
    void consume_primitive_field(char type_code);
    char array_component_type(const std::string& class_name) const;
    std::uint64_t read_string_node(std::size_t offset, bool long_form);

    std::uint64_t resolve_reference(std::uint32_t handle, std::size_t offset,
                                   std::size_t handle_offset, ReferenceContext context);
    void process_reset(std::size_t offset);

    ByteReader reader_;
    AuditConfig config_;
    StreamModel model_;
    std::uint32_t next_handle_ = BASE_WIRE_HANDLE;
    std::uint32_t generation_ = 0;
    std::uint32_t depth_ = 0;
};

} // namespace gsb::jser::detail
