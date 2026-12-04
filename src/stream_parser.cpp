#include "stream_parser.hpp"

#include <cstdio>
#include <limits>
#include <unordered_set>

namespace gsb::jser::detail {

namespace {

std::string hex_tag(std::uint8_t tag) {
    static const char digits[] = "0123456789ABCDEF";
    std::string value = "0x";
    value.push_back(digits[(tag >> 4) & 0x0F]);
    value.push_back(digits[tag & 0x0F]);
    return value;
}

} // namespace

StreamParser::DepthGuard::DepthGuard(StreamParser& owner) : parser(owner) {
    entered = parser.enter_depth();
}

StreamParser::DepthGuard::~DepthGuard() {
    if (entered) {
        parser.leave_depth();
    }
}

StreamParser::StreamParser(const std::uint8_t* data, std::size_t size, AuditConfig config)
    : reader_(data, size), config_(std::move(config)) {}

void StreamParser::add_issue(FindingCode code, FindingSeverity severity, std::size_t offset,
                             std::string message, std::string detail) {
    Finding finding;
    finding.offset = offset;
    finding.code = code;
    finding.severity = severity;
    finding.code_name = finding_code_name(code);
    finding.message = std::move(message);
    finding.detail = std::move(detail);
    model_.issues.push_back(std::move(finding));
}

void StreamParser::report_reader_failure() {
    if (reader_.failed() && !model_.reader_error_reported) {
        model_.reader_error_reported = true;
        model_.reader_error_offset = reader_.error_offset();
        add_issue(FindingCode::TruncatedStream, FindingSeverity::Critical,
                  reader_.error_offset(), "Truncated Java serialization stream",
                  "A declared length or fixed-width value extends past the input buffer.");
        model_.parse_completed = false;
    }
}

bool StreamParser::enter_depth() {
    ++depth_;
    model_.max_depth = std::max(model_.max_depth, static_cast<std::uint64_t>(depth_));
    if (depth_ > config_.max_recursion_depth) {
        add_issue(FindingCode::DepthLimitExceeded, FindingSeverity::Critical,
                  reader_.position(), "Parser recursion depth exceeds configured bound",
                  "depth=" + std::to_string(depth_) +
                      " limit=" + std::to_string(config_.max_recursion_depth));
        model_.parse_completed = false;
        return false;
    }
    return true;
}

void StreamParser::leave_depth() {
    if (depth_ > 0) {
        --depth_;
    }
}

std::uint64_t StreamParser::add_node(NodeKind kind, std::size_t offset) {
    if (model_.nodes.size() >= config_.max_nodes) {
        add_issue(FindingCode::NodeBudgetExceeded, FindingSeverity::Critical, offset,
                  "Stream graph node budget exhausted",
                  "nodes=" + std::to_string(model_.nodes.size()) +
                      " limit=" + std::to_string(config_.max_nodes));
        model_.parse_completed = false;
        return 0;
    }
    GraphNode node;
    node.id = static_cast<std::uint64_t>(model_.nodes.size()) + 1;
    node.kind = kind;
    node.offset = offset;
    model_.nodes.push_back(std::move(node));
    return model_.nodes.back().id;
}

std::uint32_t StreamParser::assign_handle(std::uint64_t node_id, NodeKind kind,
                                          std::size_t offset) {
    if (node_id == 0 || next_handle_ == std::numeric_limits<std::uint32_t>::max()) {
        add_issue(FindingCode::NodeBudgetExceeded, FindingSeverity::Critical, offset,
                  "Wire handle table exhausted");
        model_.parse_completed = false;
        return 0;
    }
    const std::uint32_t handle = next_handle_++;
    model_.handles.push_back(HandleRecord{handle, generation_, node_id, kind, offset});
    model_.active_handles.emplace(handle, node_id);
    GraphNode& node = model_.nodes[static_cast<std::size_t>(node_id - 1)];
    node.handle = handle;
    node.generation = generation_;
    return handle;
}

void StreamParser::add_edge(std::uint64_t source, std::uint64_t target, std::size_t offset,
                            EdgeKind kind, std::string field, std::uint32_t wire_handle) {
    if (target == 0) {
        return;
    }
    const std::uint64_t edge_budget =
        config_.max_nodes > std::numeric_limits<std::uint64_t>::max() / 16
            ? std::numeric_limits<std::uint64_t>::max()
            : config_.max_nodes * 16;
    if (model_.edges.size() >= edge_budget) {
        add_issue(FindingCode::NodeBudgetExceeded, FindingSeverity::Critical, offset,
                  "Stream graph edge budget exhausted",
                  "edges=" + std::to_string(model_.edges.size()) +
                      " limit=" + std::to_string(edge_budget));
        model_.parse_completed = false;
        return;
    }
    model_.edges.push_back(
        GraphEdge{source, target, offset, kind, std::move(field), wire_handle});
}

bool StreamParser::parse_header() {
    if (reader_.remaining() < 4) {
        add_issue(FindingCode::TruncatedStream, FindingSeverity::Critical, 0,
                  "Stream is shorter than STREAM_MAGIC and STREAM_VERSION");
        model_.parse_completed = false;
        return false;
    }
    model_.magic = reader_.u16_be();
    model_.version = reader_.u16_be();
    if (model_.magic != STREAM_MAGIC) {
        char magic_buffer[5];
        std::snprintf(magic_buffer, sizeof(magic_buffer), "%04X",
                      static_cast<unsigned>(model_.magic));
        add_issue(FindingCode::InvalidMagic, FindingSeverity::Critical, 0,
                  "Invalid Java serialization stream magic",
                  std::string("expected 0xACED, actual 0x") + magic_buffer);
        model_.parse_completed = false;
        return false;
    }
    if (model_.version != STREAM_VERSION) {
        char version_buffer[5];
        std::snprintf(version_buffer, sizeof(version_buffer), "%04X",
                      static_cast<unsigned>(model_.version));
        add_issue(FindingCode::InvalidVersion, FindingSeverity::Critical, 2,
                  "Unsupported Java serialization stream version",
                  std::string("expected 0x0005, actual 0x") + version_buffer);
        model_.parse_completed = false;
        return false;
    }
    return true;
}

StreamModel StreamParser::parse() {
    if (!parse_header()) {
        return std::move(model_);
    }
    parse_top_level();
    report_reader_failure();
    return std::move(model_);
}

void StreamParser::parse_top_level() {
    while (reader_.remaining() > 0 && model_.parse_completed) {
        const std::size_t offset = reader_.position();
        const std::uint8_t tag = reader_.u8();
        if (!reader_.ok()) {
            report_reader_failure();
            break;
        }
        ++model_.top_level_items;

        switch (tag) {
            case TC_RESET:
                process_reset(offset);
                break;
            case TC_ENDBLOCKDATA:
                add_issue(FindingCode::UnexpectedEndBlock, FindingSeverity::Critical, offset,
                          "TC_ENDBLOCKDATA without an open block-data context");
                model_.parse_completed = false;
                break;
            case TC_BLOCKDATA:
                skip_block_data(offset, false);
                break;
            case TC_BLOCKDATALONG:
                skip_block_data(offset, true);
                break;
            default:
                parse_value_tag(offset, tag, 0, "top-level");
                break;
        }

        if (!reader_.ok()) {
            report_reader_failure();
            break;
        }
    }
}

std::uint64_t StreamParser::parse_current_value(std::uint64_t source, std::string field) {
    const std::size_t offset = reader_.position();
    const std::uint8_t tag = reader_.u8();
    if (!reader_.ok()) {
        report_reader_failure();
        return 0;
    }
    return parse_value_tag(offset, tag, source, std::move(field));
}

std::uint64_t StreamParser::parse_value_tag(std::size_t offset, std::uint8_t tag,
                                            std::uint64_t source, std::string field) {
    DepthGuard depth_guard(*this);
    if (!depth_guard.entered) {
        return 0;
    }

    switch (tag) {
        case TC_NULL:
            return 0;

        case TC_REFERENCE: {
            const std::size_t handle_offset = reader_.position();
            const std::uint32_t handle = reader_.u32_be();
            if (!reader_.ok()) {
                report_reader_failure();
                return 0;
            }
            const std::uint64_t target =
                resolve_reference(handle, offset, handle_offset, ReferenceContext::Value);
            if (target != 0) {
                add_edge(source, target, offset, EdgeKind::Data, field, handle);
            }
            return target;
        }

        case TC_CLASSDESC: {
            const std::uint64_t id = parse_normal_class_descriptor(offset);
            if (id != 0) {
                add_edge(source, id, offset, EdgeKind::Data, field);
            }
            return id;
        }

        case TC_PROXYCLASSDESC: {
            const std::uint64_t id = parse_proxy_class_descriptor(offset);
            if (id != 0) {
                add_edge(source, id, offset, EdgeKind::Data, field);
            }
            return id;
        }

        case TC_OBJECT:
            return parse_object(offset, source, std::move(field));

        case TC_STRING:
            return parse_string(offset, false, source, std::move(field));

        case TC_LONGSTRING:
            return parse_string(offset, true, source, std::move(field));

        case TC_ARRAY:
            return parse_array(offset, source, std::move(field));

        case TC_CLASS:
            return parse_class_value(offset, source, std::move(field));

        case TC_ENUM:
            return parse_enum(offset, source, std::move(field));

        case TC_BLOCKDATA:
            skip_block_data(offset, false);
            return 0;

        case TC_BLOCKDATALONG:
            skip_block_data(offset, true);
            return 0;

        case TC_ENDBLOCKDATA:
            add_issue(FindingCode::UnexpectedEndBlock, FindingSeverity::Critical, offset,
                      "TC_ENDBLOCKDATA encountered outside a block-data consumer");
            model_.parse_completed = false;
            return 0;

        case TC_RESET:
            process_reset(offset);
            return 0;

        case TC_EXCEPTION:
            ++model_.exception_markers;
            return parse_current_value(source, field.empty() ? "exception" : field);

        default:
            add_issue(FindingCode::InvalidTypeCode, FindingSeverity::Critical, offset,
                      "Unrecognized Java serialization type code",
                      "tag=" + hex_tag(tag));
            if (source == 0 && model_.top_level_items > 1) {
                add_issue(FindingCode::TrailingBytes, FindingSeverity::Critical, offset,
                          "Hidden trailing bytes follow a complete top-level stream item",
                          "unexpected tag=" + hex_tag(tag));
            }
            model_.parse_completed = false;
            return 0;
    }
}

std::uint64_t StreamParser::parse_class_descriptor_at(ReferenceContext context) {
    const std::size_t offset = reader_.position();
    const std::uint8_t tag = reader_.u8();
    if (!reader_.ok()) {
        report_reader_failure();
        return 0;
    }
    return parse_class_descriptor_tag(offset, tag, context);
}

std::uint64_t StreamParser::parse_class_descriptor_tag(std::size_t offset, std::uint8_t tag,
                                                       ReferenceContext context) {
    DepthGuard depth_guard(*this);
    if (!depth_guard.entered) {
        return 0;
    }

    switch (tag) {
        case TC_CLASSDESC:
            return parse_normal_class_descriptor(offset);
        case TC_PROXYCLASSDESC:
            return parse_proxy_class_descriptor(offset);
        case TC_REFERENCE: {
            const std::size_t handle_offset = reader_.position();
            const std::uint32_t handle = reader_.u32_be();
            if (!reader_.ok()) {
                report_reader_failure();
                return 0;
            }
            return resolve_reference(handle, offset, handle_offset, context);
        }
        default:
            add_issue(FindingCode::InvalidTypeCode, FindingSeverity::Critical, offset,
                      "Expected TC_CLASSDESC, TC_PROXYCLASSDESC, or TC_REFERENCE",
                      "tag=" + hex_tag(tag));
            model_.parse_completed = false;
            return 0;
    }
}

std::uint64_t StreamParser::parse_optional_super_descriptor(std::size_t& super_offset) {
    super_offset = reader_.position();
    const std::uint8_t tag = reader_.u8();
    if (!reader_.ok()) {
        report_reader_failure();
        return 0;
    }
    if (tag == TC_NULL) {
        return 0;
    }
    return parse_class_descriptor_tag(super_offset, tag, ReferenceContext::ClassDescriptor);
}

std::uint64_t StreamParser::parse_normal_class_descriptor(std::size_t offset) {
    const std::string class_name = reader_.read_java_utf();
    if (!reader_.ok()) {
        report_reader_failure();
        return 0;
    }
    const std::uint64_t serial_uid = reader_.u64_be();
    if (!reader_.ok()) {
        report_reader_failure();
        return 0;
    }

    const std::uint64_t id = add_node(NodeKind::ClassDescriptor, offset);
    if (id == 0) {
        return 0;
    }
    model_.nodes[static_cast<std::size_t>(id - 1)].name = class_name;
    model_.nodes[static_cast<std::size_t>(id - 1)].serial_uid = serial_uid;
    model_.nodes[static_cast<std::size_t>(id - 1)].has_serial_uid = true;
    assign_handle(id, NodeKind::ClassDescriptor, offset);

    parse_class_descriptor_info(id);
    return id;
}

std::uint64_t StreamParser::parse_proxy_class_descriptor(std::size_t offset) {
    const std::uint32_t interface_count = reader_.u32_be();
    if (!reader_.ok()) {
        report_reader_failure();
        return 0;
    }
    if (static_cast<std::uint64_t>(interface_count) > config_.max_nodes) {
        add_issue(FindingCode::NodeBudgetExceeded, FindingSeverity::Critical, offset,
                  "Proxy interface count exceeds node budget",
                  "interfaces=" + std::to_string(interface_count));
        model_.parse_completed = false;
        return 0;
    }

    std::vector<std::string> interfaces;
    interfaces.reserve(interface_count);
    for (std::uint32_t i = 0; i < interface_count; ++i) {
        interfaces.push_back(reader_.read_java_utf());
        if (!reader_.ok()) {
            report_reader_failure();
            return 0;
        }
    }

    const std::uint64_t id = add_node(NodeKind::ProxyDescriptor, offset);
    if (id == 0) {
        return 0;
    }
    model_.nodes[static_cast<std::size_t>(id - 1)].interfaces = std::move(interfaces);
    assign_handle(id, NodeKind::ProxyDescriptor, offset);

    parse_class_descriptor_info(id);
    return id;
}

void StreamParser::parse_class_descriptor_info(std::uint64_t node_id) {
    const std::uint8_t flags = reader_.u8();
    const std::uint16_t field_count = reader_.u16_be();
    if (!reader_.ok()) {
        report_reader_failure();
        return;
    }
    model_.nodes[static_cast<std::size_t>(node_id - 1)].flags = flags;
    model_.nodes[static_cast<std::size_t>(node_id - 1)].has_flags = true;

    if (static_cast<std::uint64_t>(field_count) > config_.max_nodes) {
        add_issue(FindingCode::NodeBudgetExceeded, FindingSeverity::Critical,
                  reader_.position(), "Field count exceeds node budget",
                  "fields=" + std::to_string(field_count));
        model_.parse_completed = false;
        return;
    }

    for (std::uint16_t i = 0; i < field_count; ++i) {
        FieldDescriptor field = parse_field_descriptor(node_id);
        if (!reader_.ok()) {
            report_reader_failure();
            return;
        }
        model_.nodes[static_cast<std::size_t>(node_id - 1)].fields.push_back(std::move(field));
    }

    parse_class_annotation(node_id);
    if (!model_.parse_completed) {
        return;
    }

    std::size_t super_offset = 0;
    const std::uint64_t super_id = parse_optional_super_descriptor(super_offset);
    if (!reader_.ok()) {
        report_reader_failure();
        return;
    }
    model_.nodes[static_cast<std::size_t>(node_id - 1)].super_id = super_id;
    if (super_id != 0) {
        add_edge(node_id, super_id, super_offset, EdgeKind::Super, "superClassDesc");
    }
}

FieldDescriptor StreamParser::parse_field_descriptor(std::uint64_t owner_id) {
    FieldDescriptor field;
    field.type_code = static_cast<char>(reader_.u8());
    field.name_offset = reader_.position();
    field.name = reader_.read_java_utf();
    if (!reader_.ok()) {
        return field;
    }

    if (field.type_code == 'L' || field.type_code == '[') {
        field.type_offset = reader_.position();
        field.class_name = parse_type_class_name(owner_id, field.type_offset);
    }
    return field;
}

std::string StreamParser::parse_type_class_name(std::uint64_t owner_id, std::size_t& type_offset) {
    type_offset = reader_.position();
    const std::uint8_t tag = reader_.u8();
    if (!reader_.ok()) {
        report_reader_failure();
        return {};
    }

    if (tag == TC_STRING || tag == TC_LONGSTRING) {
        const std::uint64_t type_node = read_string_node(type_offset, tag == TC_LONGSTRING);
        if (type_node != 0) {
            add_edge(owner_id, type_node, type_offset, EdgeKind::ClassReference,
                     "fieldTypeName");
            return model_.nodes[static_cast<std::size_t>(type_node - 1)].name;
        }
        return {};
    }

    if (tag == TC_REFERENCE) {
        const std::size_t handle_offset = reader_.position();
        const std::uint32_t handle = reader_.u32_be();
        if (!reader_.ok()) {
            report_reader_failure();
            return {};
        }
        const std::uint64_t type_node =
            resolve_reference(handle, type_offset, handle_offset, ReferenceContext::FieldTypeName);
        if (type_node != 0) {
            add_edge(owner_id, type_node, type_offset, EdgeKind::ClassReference,
                     "fieldTypeName", handle);
            return model_.nodes[static_cast<std::size_t>(type_node - 1)].name;
        }
        return {};
    }

    add_issue(FindingCode::InvalidFieldDescriptor, FindingSeverity::Critical, type_offset,
              "Object field descriptor lacks TC_STRING or TC_REFERENCE type name",
              "tag=" + hex_tag(tag));
    model_.parse_completed = false;
    return {};
}

void StreamParser::parse_class_annotation(std::uint64_t owner) {
    const std::size_t start_offset = reader_.position();
    parse_block_contents(owner, "classAnnotation", start_offset);
}

void StreamParser::parse_block_contents(std::uint64_t owner, const std::string& context,
                                       std::size_t start_offset) {
    while (model_.parse_completed && reader_.ok()) {
        if (reader_.remaining() == 0) {
            add_issue(FindingCode::UnclosedBlock, FindingSeverity::Critical, start_offset,
                      "Block-data context is not terminated by TC_ENDBLOCKDATA",
                      "context=" + context);
            model_.parse_completed = false;
            return;
        }

        const std::size_t offset = reader_.position();
        const std::uint8_t tag = reader_.u8();
        if (!reader_.ok()) {
            report_reader_failure();
            return;
        }

        if (tag == TC_ENDBLOCKDATA) {
            return;
        }
        if (tag == TC_BLOCKDATA) {
            skip_block_data(offset, false);
        } else if (tag == TC_BLOCKDATALONG) {
            skip_block_data(offset, true);
        } else if (tag == TC_RESET) {
            process_reset(offset);
        } else {
            parse_value_tag(offset, tag, owner, context);
        }
    }
}

void StreamParser::skip_block_data(std::size_t offset, bool long_form) {
    BlockChunk chunk;
    chunk.offset = offset;
    chunk.long_form = long_form;
    if (long_form) {
        chunk.length = reader_.u32_be();
    } else {
        chunk.length = reader_.u8();
    }
    if (!reader_.ok()) {
        report_reader_failure();
        return;
    }
    reader_.skip(chunk.length);
    model_.blocks.push_back(chunk);
    if (!reader_.ok()) {
        report_reader_failure();
    }
}

std::uint64_t StreamParser::parse_object(std::size_t offset, std::uint64_t source,
                                          std::string field) {
    const std::uint64_t descriptor_id =
        parse_class_descriptor_at(ReferenceContext::ClassDescriptor);
    if (descriptor_id == 0 || !model_.parse_completed) {
        return 0;
    }

    const std::uint64_t id = add_node(NodeKind::Object, offset);
    if (id == 0) {
        return 0;
    }
    model_.nodes[static_cast<std::size_t>(id - 1)].class_desc_id = descriptor_id;
    assign_handle(id, NodeKind::Object, offset);
    add_edge(id, descriptor_id, offset, EdgeKind::ClassReference, "classDesc");
    add_edge(source, id, offset, EdgeKind::Data, std::move(field));

    parse_object_data(id);
    return id;
}

char StreamParser::array_component_type(const std::string& class_name) const {
    std::size_t index = 0;
    while (index < class_name.size() && class_name[index] == '[') {
        ++index;
    }
    if (index >= class_name.size()) {
        return 'L';
    }
    const char component = class_name[index];
    if (component == 'L' || component == '[') {
        return 'L';
    }
    switch (component) {
        case 'B':
        case 'C':
        case 'D':
        case 'F':
        case 'I':
        case 'J':
        case 'S':
        case 'Z':
            return component;
        default:
            return 'L';
    }
}

void StreamParser::parse_array_data(std::uint64_t array_id, std::uint64_t length,
                                    char component) {
    if (component == 'L') {
        for (std::uint64_t index = 0; index < length && model_.parse_completed && reader_.ok();
             ++index) {
            parse_current_value(array_id, "arrayElement");
        }
        return;
    }

    unsigned width = 0;
    switch (component) {
        case 'B':
        case 'Z':
            width = 1;
            break;
        case 'C':
        case 'S':
            width = 2;
            break;
        case 'F':
        case 'I':
            width = 4;
            break;
        case 'D':
        case 'J':
            width = 8;
            break;
        default:
            add_issue(FindingCode::InvalidFieldDescriptor, FindingSeverity::Critical,
                      reader_.position(), "Unknown primitive array component type",
                      std::string("component=") + component);
            model_.parse_completed = false;
            return;
    }

    std::uint64_t byte_count = 0;
    if (__builtin_mul_overflow(length, static_cast<std::uint64_t>(width), &byte_count)) {
        add_issue(FindingCode::ArrayLengthRedline, FindingSeverity::Critical,
                  model_.nodes[static_cast<std::size_t>(array_id - 1)].offset,
                  "Array byte length overflows 64-bit bounds");
        model_.parse_completed = false;
        return;
    }
    reader_.skip(byte_count);
    if (!reader_.ok()) {
        report_reader_failure();
    }
}

std::uint64_t StreamParser::parse_array(std::size_t offset, std::uint64_t source,
                                        std::string field) {
    const std::uint64_t descriptor_id =
        parse_class_descriptor_at(ReferenceContext::ClassDescriptor);
    if (descriptor_id == 0 || !model_.parse_completed) {
        return 0;
    }

    const std::uint32_t raw_length = reader_.u32_be();
    if (!reader_.ok()) {
        report_reader_failure();
        return 0;
    }
    const std::int32_t signed_length = static_cast<std::int32_t>(raw_length);
    if (signed_length < 0) {
        add_issue(FindingCode::ArrayLengthRedline, FindingSeverity::Critical, offset,
                  "TC_ARRAY length is negative", "length=" + std::to_string(signed_length));
        model_.parse_completed = false;
        return 0;
    }

    const std::uint64_t length = static_cast<std::uint32_t>(signed_length);
    const std::uint64_t id = add_node(NodeKind::Array, offset);
    if (id == 0) {
        return 0;
    }
    GraphNode& array_node = model_.nodes[static_cast<std::size_t>(id - 1)];
    array_node.class_desc_id = descriptor_id;
    array_node.array_length = length;
    array_node.array_component =
        array_component_type(model_.nodes[static_cast<std::size_t>(descriptor_id - 1)].name);
    assign_handle(id, NodeKind::Array, offset);
    add_edge(id, descriptor_id, offset, EdgeKind::ClassReference, "classDesc");
    add_edge(source, id, offset, EdgeKind::Data, std::move(field));

    parse_array_data(id, length, array_node.array_component);
    return id;
}

std::uint64_t StreamParser::read_string_node(std::size_t offset, bool long_form) {
    std::uint64_t length = 0;
    if (long_form) {
        length = reader_.u64_be();
    } else {
        length = reader_.u16_be();
    }
    if (!reader_.ok()) {
        report_reader_failure();
        return 0;
    }
    if (length > static_cast<std::uint64_t>(reader_.remaining())) {
        reader_.skip(length);
        report_reader_failure();
        return 0;
    }

    const std::uint64_t id = add_node(NodeKind::String, offset);
    if (id == 0) {
        return 0;
    }
    model_.nodes[static_cast<std::size_t>(id - 1)].name =
        reader_.read_modified_utf(static_cast<std::size_t>(length));
    if (!reader_.ok()) {
        report_reader_failure();
        return 0;
    }
    assign_handle(id, NodeKind::String, offset);
    return id;
}

std::uint64_t StreamParser::parse_string(std::size_t offset, bool long_form,
                                         std::uint64_t source, std::string field) {
    const std::uint64_t id = read_string_node(offset, long_form);
    if (id != 0) {
        add_edge(source, id, offset, EdgeKind::Data, std::move(field));
    }
    return id;
}

std::uint64_t StreamParser::parse_class_value(std::size_t offset, std::uint64_t source,
                                             std::string field) {
    const std::uint64_t descriptor_id =
        parse_class_descriptor_at(ReferenceContext::ClassDescriptor);
    if (descriptor_id == 0 || !model_.parse_completed) {
        return 0;
    }
    const std::uint64_t id = add_node(NodeKind::ClassValue, offset);
    if (id == 0) {
        return 0;
    }
    model_.nodes[static_cast<std::size_t>(id - 1)].class_desc_id = descriptor_id;
    assign_handle(id, NodeKind::ClassValue, offset);
    add_edge(id, descriptor_id, offset, EdgeKind::ClassReference, "classDesc");
    add_edge(source, id, offset, EdgeKind::Data, std::move(field));
    return id;
}

std::uint64_t StreamParser::parse_enum(std::size_t offset, std::uint64_t source,
                                       std::string field) {
    const std::uint64_t descriptor_id =
        parse_class_descriptor_at(ReferenceContext::ClassDescriptor);
    if (descriptor_id == 0 || !model_.parse_completed) {
        return 0;
    }
    const std::uint64_t id = add_node(NodeKind::Enum, offset);
    if (id == 0) {
        return 0;
    }
    model_.nodes[static_cast<std::size_t>(id - 1)].class_desc_id = descriptor_id;
    assign_handle(id, NodeKind::Enum, offset);
    add_edge(id, descriptor_id, offset, EdgeKind::ClassReference, "classDesc");
    add_edge(source, id, offset, EdgeKind::Data, std::move(field));

    model_.nodes[static_cast<std::size_t>(id - 1)].name = reader_.read_java_utf();
    if (!reader_.ok()) {
        report_reader_failure();
        return 0;
    }
    return id;
}

void StreamParser::parse_object_data(std::uint64_t object_id) {
    const std::uint64_t descriptor_id =
        model_.nodes[static_cast<std::size_t>(object_id - 1)].class_desc_id;
    if (descriptor_id == 0 || descriptor_id > model_.nodes.size()) {
        add_issue(FindingCode::InvalidTypeCode, FindingSeverity::Critical,
                  model_.nodes[static_cast<std::size_t>(object_id - 1)].offset,
                  "Object lacks a valid class descriptor");
        model_.parse_completed = false;
        return;
    }

    const GraphNode& descriptor = model_.nodes[static_cast<std::size_t>(descriptor_id - 1)];
    const std::uint8_t flags = descriptor.flags;
    const bool has_flags = descriptor.has_flags;
    const std::size_t data_start = reader_.position();

    const bool serializable = has_flags && (flags & SC_SERIALIZABLE) != 0;
    const bool externalizable = has_flags && (flags & SC_EXTERNALIZABLE) != 0;
    const bool write_method = has_flags && (flags & SC_WRITE_METHOD) != 0;
    const bool block_data = has_flags && (flags & SC_BLOCK_DATA) != 0;

    if (externalizable) {
        if (block_data) {
            parse_block_contents(object_id, "externalizableData", data_start);
        } else {
            parse_declared_field_chain(object_id, descriptor_id);
        }
    } else if (write_method) {
        parse_block_contents(object_id, "writeObjectData", data_start);
    } else {
        parse_declared_field_chain(object_id, descriptor_id);
    }

    (void)serializable;
}

void StreamParser::parse_declared_field_chain(std::uint64_t owner,
                                               std::uint64_t descriptor_id) {
    std::unordered_set<std::uint64_t> visited;
    std::uint64_t current = descriptor_id;
    while (current != 0 && current <= model_.nodes.size() && model_.parse_completed) {
        if (!visited.insert(current).second) {
            return;
        }
        const std::uint64_t next_descriptor =
            model_.nodes[static_cast<std::size_t>(current - 1)].super_id;
        const std::vector<FieldDescriptor> fields =
            model_.nodes[static_cast<std::size_t>(current - 1)].fields;

        for (const FieldDescriptor& field : fields) {
            if (field.type_code == 'L' || field.type_code == '[') {
                parse_current_value(owner, field.name);
            } else {
                consume_primitive_field(field.type_code);
            }
            if (!reader_.ok()) {
                report_reader_failure();
                return;
            }
        }
        current = next_descriptor;
    }
}

void StreamParser::consume_primitive_field(char type_code) {
    switch (type_code) {
        case 'B':
        case 'Z':
            reader_.u8();
            break;
        case 'C':
        case 'S':
            reader_.u16_be();
            break;
        case 'F':
        case 'I':
            reader_.u32_be();
            break;
        case 'D':
        case 'J':
            reader_.u64_be();
            break;
        default:
            add_issue(FindingCode::InvalidFieldDescriptor, FindingSeverity::Critical,
                      reader_.position(), "Unknown primitive field type code",
                      std::string("type=") + type_code);
            model_.parse_completed = false;
            break;
    }
}

std::uint64_t StreamParser::resolve_reference(std::uint32_t handle, std::size_t offset,
                                              std::size_t handle_offset,
                                              ReferenceContext context) {
    ReferenceRecord record;
    record.offset = offset;
    record.handle_offset = handle_offset;
    record.handle = handle;
    record.generation = generation_;
    record.context = context;

    const auto found = model_.active_handles.find(handle);
    if (found == model_.active_handles.end()) {
        record.resolution =
            handle < BASE_WIRE_HANDLE ? ReferenceResolution::OutOfRange
                                      : ReferenceResolution::Forward;
        model_.references.push_back(record);
        return 0;
    }

    const std::uint64_t target = found->second;
    record.target_node = target;
    record.actual_kind = model_.nodes[static_cast<std::size_t>(target - 1)].kind;

    bool accepted = false;
    if (context == ReferenceContext::ClassDescriptor) {
        accepted = record.actual_kind == NodeKind::ClassDescriptor ||
                   record.actual_kind == NodeKind::ProxyDescriptor;
    } else if (context == ReferenceContext::FieldTypeName) {
        accepted = record.actual_kind == NodeKind::String;
    } else {
        accepted = record.actual_kind == NodeKind::Object ||
                   record.actual_kind == NodeKind::Array ||
                   record.actual_kind == NodeKind::String ||
                   record.actual_kind == NodeKind::ClassValue ||
                   record.actual_kind == NodeKind::Enum;
    }
    record.type_mismatch = !accepted;
    model_.references.push_back(record);
    return target;
}

void StreamParser::process_reset(std::size_t offset) {
    ResetEvent event;
    event.offset = offset;
    event.generation_after = generation_ + 1;
    event.handles_before_reset = static_cast<std::uint32_t>(model_.active_handles.size());
    model_.resets.push_back(event);
    model_.active_handles.clear();
    next_handle_ = BASE_WIRE_HANDLE;
    ++generation_;
}

} // namespace gsb::jser::detail
