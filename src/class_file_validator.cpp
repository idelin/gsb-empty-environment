#include "classguard/class_file_validator.h"

#include <cstdint>
#include <fstream>
#include <initializer_list>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

namespace classguard {
namespace {

struct ParseError {
    ErrorCode code;
    std::size_t offset;
    std::string message;
};

[[noreturn]] void fail(ErrorCode code, std::size_t offset, std::string message) {
    throw ParseError{code, offset, std::move(message)};
}

class Reader {
public:
    Reader(const std::uint8_t* data, std::size_t size, std::size_t absolute_start = 0)
        : data_(data), size_(size), absolute_start_(absolute_start) {}

    [[nodiscard]] std::size_t absolute_offset() const { return absolute_start_ + position_; }
    [[nodiscard]] std::size_t remaining() const { return size_ - position_; }
    [[nodiscard]] bool at_end() const { return position_ == size_; }

    std::uint8_t read_u1() {
        ensure(1);
        const std::uint8_t value = data_[position_];
        ++position_;
        return value;
    }

    std::uint16_t read_u2() {
        ensure(2);
        const std::uint16_t value =
            static_cast<std::uint16_t>((static_cast<std::uint16_t>(data_[position_]) << 8U) |
                                       static_cast<std::uint16_t>(data_[position_ + 1U]));
        position_ += 2U;
        return value;
    }

    std::uint32_t read_u4() {
        ensure(4);
        const std::uint32_t value =
            (static_cast<std::uint32_t>(data_[position_]) << 24U) |
            (static_cast<std::uint32_t>(data_[position_ + 1U]) << 16U) |
            (static_cast<std::uint32_t>(data_[position_ + 2U]) << 8U) |
            static_cast<std::uint32_t>(data_[position_ + 3U]);
        position_ += 4U;
        return value;
    }

    std::string read_string(std::uint16_t length) {
        const std::size_t byte_length = static_cast<std::size_t>(length);
        ensure(byte_length);
        std::string value(reinterpret_cast<const char*>(data_ + position_), byte_length);
        position_ += byte_length;
        return value;
    }

    std::vector<std::uint8_t> read_bytes(std::size_t length) {
        ensure(length);
        std::vector<std::uint8_t> value(data_ + position_, data_ + position_ + length);
        position_ += length;
        return value;
    }

    void skip(std::size_t length) {
        ensure(length);
        position_ += length;
    }

private:
    void ensure(std::size_t length) {
        if (length > remaining()) {
            fail(ErrorCode::truncated_file, absolute_offset(),
                 "unexpected end of class file while reading " + std::to_string(length) + " bytes");
        }
    }

    const std::uint8_t* data_;
    std::size_t size_;
    std::size_t position_ = 0;
    std::size_t absolute_start_;
};

struct ConstantPoolEntry {
    std::uint8_t tag = 0;
    bool occupied = false;
    bool placeholder = false;
    std::uint16_t first = 0;
    std::uint16_t second = 0;
    std::uint8_t kind = 0;
    std::string utf8;
    std::size_t offset = 0;
};

enum class AttributeContext : std::uint8_t {
    class_file,
    field,
    method,
    code,
    record_component,
};

struct CodeInfo {
    std::uint16_t max_stack = 0;
    std::uint16_t max_locals = 0;
    std::uint32_t code_length = 0;
    std::vector<bool> instruction_starts;
    std::vector<std::uint8_t> opcodes;

    [[nodiscard]] bool is_instruction_start(std::uint32_t pc) const {
        const std::size_t index = static_cast<std::size_t>(pc);
        return index < instruction_starts.size() && instruction_starts[index];
    }

    [[nodiscard]] bool is_boundary(std::uint32_t pc) const {
        if (pc == code_length) {
            return true;
        }
        return is_instruction_start(pc);
    }
};

constexpr std::uint16_t kAccPublic = 0x0001U;
constexpr std::uint16_t kAccPrivate = 0x0002U;
constexpr std::uint16_t kAccProtected = 0x0004U;
constexpr std::uint16_t kAccStatic = 0x0008U;
constexpr std::uint16_t kAccFinal = 0x0010U;
constexpr std::uint16_t kAccSuper = 0x0020U;
constexpr std::uint16_t kAccSynchronized = 0x0020U;
constexpr std::uint16_t kAccVolatile = 0x0040U;
constexpr std::uint16_t kAccBridge = 0x0040U;
constexpr std::uint16_t kAccTransient = 0x0080U;
constexpr std::uint16_t kAccVarargs = 0x0080U;
constexpr std::uint16_t kAccNative = 0x0100U;
constexpr std::uint16_t kAccInterface = 0x0200U;
constexpr std::uint16_t kAccAbstract = 0x0400U;
constexpr std::uint16_t kAccStrictfp = 0x0800U;
constexpr std::uint16_t kAccSynthetic = 0x1000U;
constexpr std::uint16_t kAccAnnotation = 0x2000U;
constexpr std::uint16_t kAccEnum = 0x4000U;
constexpr std::uint16_t kAccModule = 0x8000U;
constexpr std::uint16_t kAccMandated = 0x8000U;

bool validate_modified_utf8(const std::string& bytes, std::size_t& bad_index) {
    const std::size_t size = bytes.size();
    std::size_t i = 0;
    while (i < size) {
        const std::uint8_t b0 = static_cast<std::uint8_t>(bytes[i]);
        if (b0 == 0x00U) {
            bad_index = i;
            return false;
        }
        if (b0 < 0x80U) {
            i += 1U;
            continue;
        }
        if ((b0 & 0xE0U) == 0xC0U) {
            if (i + 1U >= size) {
                bad_index = i;
                return false;
            }
            const std::uint8_t b1 = static_cast<std::uint8_t>(bytes[i + 1U]);
            if ((b1 & 0xC0U) != 0x80U) {
                bad_index = i;
                return false;
            }
            if (b0 == 0xC0U) {
                if (b1 != 0x80U) {
                    bad_index = i;
                    return false;
                }
            } else {
                const std::uint16_t code_unit =
                    static_cast<std::uint16_t>(((static_cast<std::uint16_t>(b0) & 0x1FU) << 6U) |
                                               (static_cast<std::uint16_t>(b1) & 0x3FU));
                if (code_unit < 0x80U) {
                    bad_index = i;
                    return false;
                }
            }
            i += 2U;
            continue;
        }
        if ((b0 & 0xF0U) == 0xE0U) {
            if (i + 2U >= size) {
                bad_index = i;
                return false;
            }
            const std::uint8_t b1 = static_cast<std::uint8_t>(bytes[i + 1U]);
            const std::uint8_t b2 = static_cast<std::uint8_t>(bytes[i + 2U]);
            if ((b1 & 0xC0U) != 0x80U || (b2 & 0xC0U) != 0x80U) {
                bad_index = i;
                return false;
            }
            const std::uint16_t code_unit =
                static_cast<std::uint16_t>(((static_cast<std::uint16_t>(b0) & 0x0FU) << 12U) |
                                           ((static_cast<std::uint16_t>(b1) & 0x3FU) << 6U) |
                                           (static_cast<std::uint16_t>(b2) & 0x3FU));
            if (code_unit < 0x800U) {
                bad_index = i;
                return false;
            }
            i += 3U;
            continue;
        }
        bad_index = i;
        return false;
    }
    return true;
}

std::uint16_t read_code_u2(const std::vector<std::uint8_t>& code, std::size_t position) {
    return static_cast<std::uint16_t>(
        (static_cast<std::uint16_t>(code[position]) << 8U) |
        static_cast<std::uint16_t>(code[position + 1U]));
}

std::int16_t read_code_s2(const std::vector<std::uint8_t>& code, std::size_t position) {
    const std::uint16_t raw = read_code_u2(code, position);
    const std::int32_t value = static_cast<std::int32_t>(raw);
    return static_cast<std::int16_t>(value >= 0x8000 ? value - 0x10000 : value);
}

std::uint32_t read_code_u4(const std::vector<std::uint8_t>& code, std::size_t position) {
    return (static_cast<std::uint32_t>(code[position]) << 24U) |
           (static_cast<std::uint32_t>(code[position + 1U]) << 16U) |
           (static_cast<std::uint32_t>(code[position + 2U]) << 8U) |
           static_cast<std::uint32_t>(code[position + 3U]);
}

std::int32_t read_code_s4(const std::vector<std::uint8_t>& code, std::size_t position) {
    const std::uint32_t raw = read_code_u4(code, position);
    const std::int64_t wide = static_cast<std::int64_t>(raw);
    return static_cast<std::int32_t>(wide >= 0x80000000LL ? wide - 0x100000000LL : wide);
}

std::size_t fixed_instruction_length(std::uint8_t opcode) {
    if (opcode <= 0x0FU) {
        return 1U;
    }
    if (opcode <= 0x14U) {
        if (opcode == 0x10U || opcode == 0x12U) {
            return 2U;
        }
        return 3U;
    }
    if (opcode <= 0x19U) {
        return 2U;
    }
    if (opcode <= 0x35U) {
        return 1U;
    }
    if (opcode <= 0x3AU) {
        return 2U;
    }
    if (opcode == 0x84U) {
        return 3U;
    }
    if (opcode <= 0x83U) {
        return 1U;
    }
    if (opcode <= 0x98U) {
        return 1U;
    }
    if (opcode <= 0xA8U) {
        return 3U;
    }
    if (opcode == 0xA9U) {
        return 2U;
    }
    if (opcode == 0xAAU || opcode == 0xABU || opcode == 0xC4U) {
        return 0U;
    }
    if (opcode <= 0xB1U) {
        return 1U;
    }
    if (opcode <= 0xB8U) {
        return 3U;
    }
    if (opcode <= 0xBAU) {
        return 5U;
    }
    if (opcode == 0xBBU) {
        return 3U;
    }
    if (opcode == 0xBCU) {
        return 2U;
    }
    if (opcode == 0xBDU) {
        return 3U;
    }
    if (opcode == 0xBEU || opcode == 0xBFU) {
        return 1U;
    }
    if (opcode == 0xC0U || opcode == 0xC1U) {
        return 3U;
    }
    if (opcode == 0xC2U || opcode == 0xC3U) {
        return 1U;
    }
    if (opcode == 0xC5U) {
        return 4U;
    }
    if (opcode == 0xC6U || opcode == 0xC7U) {
        return 3U;
    }
    if (opcode == 0xC8U || opcode == 0xC9U) {
        return 5U;
    }
    return 0U;
}

bool is_two_slot_local_descriptor(const std::string& descriptor) {
    return !descriptor.empty() && (descriptor[0] == 'J' || descriptor[0] == 'D');
}

class Validator {
public:
    Validator(const std::uint8_t* data, std::size_t size, const ValidationOptions& options)
        : options_(options), data_(data), size_(size), reader_(data, size), cp_entries_(0) {}

    ValidationResult run() {
        if (size_ > options_.max_file_size) {
            fail(ErrorCode::input_too_large, 0,
                 "class file exceeds configured size limit of " +
                     std::to_string(options_.max_file_size) + " bytes");
        }
        if (data_ == nullptr && size_ != 0U) {
            fail(ErrorCode::io_error, 0, "null input buffer with non-zero size");
        }

        parse_header_and_constant_pool();
        detect_constant_pool_cycles();
        validate_constant_pool_references();
        parse_class_declaration();
        parse_interfaces();
        parse_members(false);
        parse_members(true);
        parse_attributes(reader_, AttributeContext::class_file, nullptr);

        if (!reader_.at_end()) {
            fail(ErrorCode::trailing_class_bytes, reader_.absolute_offset(),
                 "trailing bytes remain after the declared class structure");
        }
        validate_dynamic_bootstrap_references();

        ValidationResult result;
        result.valid = true;
        result.major_version = result_.major_version;
        result.minor_version = result_.minor_version;
        result.constant_pool_count = result_.constant_pool_count;
        result.fields_validated = result_.fields_validated;
        result.methods_validated = result_.methods_validated;
        result.code_attributes_validated = result_.code_attributes_validated;
        return result;
    }

private:
    void parse_header_and_constant_pool() {
        const std::uint32_t magic = reader_.read_u4();
        if (magic != 0xCAFEBABEU) {
            fail(ErrorCode::invalid_magic, 0, "class file magic must be 0xCAFEBABE");
        }
        result_.minor_version = reader_.read_u2();
        result_.major_version = reader_.read_u2();
        if (result_.major_version < 45U || result_.major_version > 66U) {
            fail(ErrorCode::unsupported_version, 6,
                 "class file major version " + std::to_string(result_.major_version) +
                     " is outside the supported range 45..66");
        }

        const std::uint16_t constant_pool_count = reader_.read_u2();
        if (constant_pool_count < 1U) {
            fail(ErrorCode::invalid_constant_pool_count, 8,
                 "constant_pool_count must be at least 1");
        }
        result_.constant_pool_count = constant_pool_count;
        cp_entries_.resize(static_cast<std::size_t>(constant_pool_count));

        std::size_t index = 1U;
        while (index < cp_entries_.size()) {
            const std::size_t entry_offset = reader_.absolute_offset();
            ConstantPoolEntry entry;
            entry.offset = entry_offset;
            entry.tag = reader_.read_u1();
            entry.occupied = true;

            switch (entry.tag) {
                case 1U: {
                    const std::uint16_t length = reader_.read_u2();
                    const std::size_t text_offset = reader_.absolute_offset();
                    entry.utf8 = reader_.read_string(length);
                    std::size_t bad_index = 0;
                    if (!validate_modified_utf8(entry.utf8, bad_index)) {
                        fail(ErrorCode::invalid_modified_utf8, text_offset + bad_index,
                             "invalid Modified UTF-8 byte sequence in Utf8 constant");
                    }
                    break;
                }
                case 3U:
                case 4U:
                    (void)reader_.read_u4();
                    break;
                case 5U:
                case 6U:
                    (void)reader_.read_u4();
                    (void)reader_.read_u4();
                    if (index + 1U >= cp_entries_.size()) {
                        fail(ErrorCode::invalid_long_double_slot, entry_offset,
                             "Long or Double constant needs a following reserved slot");
                    }
                    cp_entries_[index + 1U].placeholder = true;
                    cp_entries_[index + 1U].offset = reader_.absolute_offset();
                    break;
                case 7U:
                case 8U:
                case 16U:
                case 19U:
                case 20U:
                    entry.first = reader_.read_u2();
                    break;
                case 9U:
                case 10U:
                case 11U:
                case 12U:
                case 17U:
                case 18U:
                    entry.first = reader_.read_u2();
                    entry.second = reader_.read_u2();
                    break;
                case 15U:
                    entry.kind = reader_.read_u1();
                    entry.second = reader_.read_u2();
                    break;
                default:
                    fail(ErrorCode::invalid_constant_pool_tag, entry_offset,
                         "unsupported constant pool tag " + std::to_string(entry.tag));
            }

            cp_entries_[index] = entry;
            if (entry.tag == 5U || entry.tag == 6U) {
                index += 2U;
            } else {
                index += 1U;
            }
        }
    }

    void detect_constant_pool_cycles() {
        const std::size_t count = cp_entries_.size();
        std::vector<std::vector<std::size_t>> edges(count);
        for (std::size_t i = 1U; i < count; ++i) {
            const ConstantPoolEntry& entry = cp_entries_[i];
            if (!entry.occupied) {
                continue;
            }
            std::vector<std::size_t> targets;
            switch (entry.tag) {
                case 7U:
                case 8U:
                case 16U:
                case 19U:
                case 20U:
                    targets.push_back(static_cast<std::size_t>(entry.first));
                    break;
                case 9U:
                case 10U:
                case 11U:
                case 12U:
                case 17U:
                case 18U:
                    targets.push_back(static_cast<std::size_t>(entry.first));
                    targets.push_back(static_cast<std::size_t>(entry.second));
                    break;
                case 15U:
                    targets.push_back(static_cast<std::size_t>(entry.second));
                    break;
                default:
                    break;
            }
            for (const std::size_t target : targets) {
                if (target < count && cp_entries_[target].occupied) {
                    edges[i].push_back(target);
                }
            }
        }

        std::vector<std::uint8_t> color(count, 0U);
        struct Frame {
            std::size_t node;
            std::size_t next_edge;
        };
        for (std::size_t root = 1U; root < count; ++root) {
            if (!cp_entries_[root].occupied || color[root] != 0U) {
                continue;
            }
            std::vector<Frame> stack;
            stack.push_back(Frame{root, 0U});
            color[root] = 1U;
            while (!stack.empty()) {
                Frame& frame = stack.back();
                if (frame.next_edge < edges[frame.node].size()) {
                    const std::size_t target = edges[frame.node][frame.next_edge];
                    ++frame.next_edge;
                    if (color[target] == 1U) {
                        fail(ErrorCode::constant_pool_cycle, cp_entries_[target].offset,
                             "constant pool reference cycle reaches entry #" +
                                 std::to_string(target));
                    }
                    if (color[target] == 0U) {
                        color[target] = 1U;
                        stack.push_back(Frame{target, 0U});
                    }
                } else {
                    color[frame.node] = 2U;
                    stack.pop_back();
                }
            }
        }
    }

    const ConstantPoolEntry& constant(std::uint16_t index, std::size_t offset,
                                      const std::string& role) const {
        if (index == 0U || static_cast<std::size_t>(index) >= cp_entries_.size()) {
            fail(ErrorCode::invalid_constant_pool_reference, offset,
                 role + " references out-of-range constant pool index " +
                     std::to_string(index));
        }
        const ConstantPoolEntry& entry = cp_entries_[static_cast<std::size_t>(index)];
        if (!entry.occupied || entry.placeholder) {
            fail(ErrorCode::invalid_constant_pool_reference, offset,
                 role + " references a reserved or empty constant pool slot " +
                     std::to_string(index));
        }
        return entry;
    }

    std::uint16_t require_constant(std::uint16_t index,
                                   std::initializer_list<std::uint8_t> expected_tags,
                                   std::size_t offset, const std::string& role) const {
        const ConstantPoolEntry& entry = constant(index, offset, role);
        bool matched = false;
        for (const std::uint8_t tag : expected_tags) {
            if (entry.tag == tag) {
                matched = true;
                break;
            }
        }
        if (!matched) {
            fail(ErrorCode::invalid_constant_pool_reference, offset,
                 role + " points to constant pool entry #" + std::to_string(index) +
                     " with incompatible tag " + std::to_string(entry.tag));
        }
        return index;
    }

    std::string require_utf8(std::uint16_t index, std::size_t offset, const std::string& role) const {
        (void)require_constant(index, {1U}, offset, role);
        return cp_entries_[static_cast<std::size_t>(index)].utf8;
    }

    std::uint16_t require_class(std::uint16_t index, std::size_t offset,
                                const std::string& role) const {
        return require_constant(index, {7U}, offset, role);
    }

    std::string class_name(std::uint16_t class_index, std::size_t offset,
                           const std::string& role) const {
        (void)require_class(class_index, offset, role);
        const ConstantPoolEntry& class_entry = cp_entries_[static_cast<std::size_t>(class_index)];
        return require_utf8(class_entry.first, offset, role + " class name");
    }

    void validate_constant_pool_references() {
        dynamic_constants_.clear();
        const std::uint16_t major = result_.major_version;
        for (std::size_t i = 1U; i < cp_entries_.size(); ++i) {
            const ConstantPoolEntry& entry = cp_entries_[i];
            if (!entry.occupied) {
                continue;
            }
            const std::size_t offset = entry.offset;
            switch (entry.tag) {
                case 1U:
                    break;
                case 3U:
                case 4U:
                case 5U:
                case 6U:
                    break;
                case 7U:
                    (void)require_utf8(entry.first, offset, "CONSTANT_Class.name_index");
                    break;
                case 8U:
                    (void)require_utf8(entry.first, offset, "CONSTANT_String.string_index");
                    break;
                case 9U:
                    (void)require_class(entry.first, offset, "CONSTANT_Fieldref.class_index");
                    (void)require_constant(entry.second, {12U}, offset,
                                           "CONSTANT_Fieldref.name_and_type_index");
                    break;
                case 10U:
                    (void)require_class(entry.first, offset, "CONSTANT_Methodref.class_index");
                    (void)require_constant(entry.second, {12U}, offset,
                                           "CONSTANT_Methodref.name_and_type_index");
                    break;
                case 11U:
                    (void)require_class(entry.first, offset,
                                        "CONSTANT_InterfaceMethodref.class_index");
                    (void)require_constant(entry.second, {12U}, offset,
                                        "CONSTANT_InterfaceMethodref.name_and_type_index");
                    break;
                case 12U:
                    (void)require_utf8(entry.first, offset, "CONSTANT_NameAndType.name_index");
                    (void)require_utf8(entry.second, offset,
                                       "CONSTANT_NameAndType.descriptor_index");
                    break;
                case 15U: {
                    if (major < 51U) {
                        fail(ErrorCode::invalid_constant_pool_tag, offset,
                             "CONSTANT_MethodHandle requires class file major version 51 or newer");
                    }
                    if (entry.kind == 0U || entry.kind > 9U) {
                        fail(ErrorCode::invalid_constant_pool_reference, offset,
                             "CONSTANT_MethodHandle.reference_kind must be in 1..9");
                    }
                    if (entry.kind <= 4U) {
                        (void)require_constant(entry.second, {9U}, offset,
                                               "CONSTANT_MethodHandle.reference_index");
                    } else if (entry.kind == 5U || entry.kind == 8U) {
                        (void)require_constant(entry.second, {10U}, offset,
                                               "CONSTANT_MethodHandle.reference_index");
                    } else if (entry.kind == 9U) {
                        (void)require_constant(entry.second, {11U}, offset,
                                               "CONSTANT_MethodHandle.reference_index");
                    } else {
                        (void)require_constant(entry.second, {10U, 11U}, offset,
                                               "CONSTANT_MethodHandle.reference_index");
                    }
                    break;
                }
                case 16U:
                    if (major < 51U) {
                        fail(ErrorCode::invalid_constant_pool_tag, offset,
                             "CONSTANT_MethodType requires class file major version 51 or newer");
                    }
                    (void)require_utf8(entry.first, offset, "CONSTANT_MethodType.descriptor_index");
                    break;
                case 17U:
                    if (major < 55U) {
                        fail(ErrorCode::invalid_constant_pool_tag, offset,
                             "CONSTANT_Dynamic requires class file major version 55 or newer");
                    }
                    dynamic_constants_.push_back(std::pair<std::uint16_t, std::size_t>(
                        entry.first, offset));
                    (void)require_constant(entry.second, {12U}, offset,
                                           "CONSTANT_Dynamic.name_and_type_index");
                    break;
                case 18U:
                    if (major < 51U) {
                        fail(ErrorCode::invalid_constant_pool_tag, offset,
                             "CONSTANT_InvokeDynamic requires class file major version 51 or newer");
                    }
                    dynamic_constants_.push_back(std::pair<std::uint16_t, std::size_t>(
                        entry.first, offset));
                    (void)require_constant(entry.second, {12U}, offset,
                                           "CONSTANT_InvokeDynamic.name_and_type_index");
                    break;
                case 19U:
                    if (major < 53U) {
                        fail(ErrorCode::invalid_constant_pool_tag, offset,
                             "CONSTANT_Module requires class file major version 53 or newer");
                    }
                    (void)require_utf8(entry.first, offset, "CONSTANT_Module.name_index");
                    break;
                case 20U:
                    if (major < 53U) {
                        fail(ErrorCode::invalid_constant_pool_tag, offset,
                             "CONSTANT_Package requires class file major version 53 or newer");
                    }
                    (void)require_utf8(entry.first, offset, "CONSTANT_Package.name_index");
                    break;
                default:
                    fail(ErrorCode::invalid_constant_pool_tag, offset,
                         "unsupported constant pool tag " + std::to_string(entry.tag));
            }
        }
    }

    void parse_class_declaration() {
        const std::size_t flags_offset = reader_.absolute_offset();
        const std::uint16_t access_flags = reader_.read_u2();
        constexpr std::uint16_t kAllowedClassFlags =
            kAccPublic | kAccFinal | kAccSuper | kAccInterface | kAccAbstract |
            kAccSynthetic | kAccAnnotation | kAccEnum | kAccModule;
        if ((access_flags & static_cast<std::uint16_t>(~kAllowedClassFlags)) != 0U) {
            fail(ErrorCode::invalid_class_access_flags, flags_offset,
                 "class access_flags contains unsupported bits");
        }
        if ((access_flags & (kAccAbstract | kAccFinal)) == (kAccAbstract | kAccFinal)) {
            fail(ErrorCode::invalid_class_access_flags, flags_offset,
                 "class cannot be both abstract and final");
        }
        if ((access_flags & kAccInterface) != 0U) {
            if ((access_flags & kAccAbstract) == 0U) {
                fail(ErrorCode::invalid_class_access_flags, flags_offset,
                     "interface class must also be abstract");
            }
            if ((access_flags & (kAccFinal | kAccSuper | kAccEnum | kAccModule)) != 0U) {
                fail(ErrorCode::invalid_class_access_flags, flags_offset,
                     "interface class has incompatible access flags");
            }
        }
        if ((access_flags & kAccAnnotation) != 0U &&
            (access_flags & kAccInterface) == 0U) {
            fail(ErrorCode::invalid_class_access_flags, flags_offset,
                 "annotation class must also be an interface");
        }
        if ((access_flags & kAccModule) != 0U &&
            (access_flags & (kAccInterface | kAccAbstract | kAccFinal | kAccEnum)) != 0U) {
            fail(ErrorCode::invalid_class_access_flags, flags_offset,
                 "module class has incompatible access flags");
        }

        const std::size_t this_class_offset = reader_.absolute_offset();
        const std::uint16_t this_class = reader_.read_u2();
        (void)require_class(this_class, this_class_offset, "this_class");
        const std::string this_name = class_name(this_class, this_class_offset, "this_class");

        const std::size_t super_class_offset = reader_.absolute_offset();
        const std::uint16_t super_class = reader_.read_u2();
        if (super_class == 0U) {
            const bool is_object = this_name == "java/lang/Object";
            const bool is_module = (access_flags & kAccModule) != 0U &&
                                   this_name == "module-info";
            if (!is_object && !is_module) {
                fail(ErrorCode::invalid_super_class, super_class_offset,
                     "only java/lang/Object and module-info may have super_class index zero");
            }
        } else {
            (void)require_class(super_class, super_class_offset, "super_class");
            if (this_class == super_class) {
                fail(ErrorCode::invalid_super_class, super_class_offset,
                     "this_class and super_class must reference different entries");
            }
        }
        if ((access_flags & kAccModule) != 0U &&
            (this_name != "module-info" || super_class != 0U)) {
            fail(ErrorCode::invalid_class_reference, this_class_offset,
                 "ACC_MODULE requires this_class module-info and super_class zero");
        }
    }

    void parse_interfaces() {
        const std::uint16_t count = reader_.read_u2();
        std::unordered_set<std::uint16_t> seen;
        std::unordered_set<std::string> seen_names;
        seen.reserve(static_cast<std::size_t>(count));
        seen_names.reserve(static_cast<std::size_t>(count));
        for (std::uint16_t i = 0U; i < count; ++i) {
            const std::size_t offset = reader_.absolute_offset();
            const std::uint16_t interface_index = reader_.read_u2();
            (void)require_class(interface_index, offset, "interfaces table entry");
            const std::string interface_name =
                class_name(interface_index, offset, "interfaces table entry");
            if (!seen.insert(interface_index).second ||
                !seen_names.insert(interface_name).second) {
                fail(ErrorCode::duplicate_interface, offset,
                     "interfaces table contains duplicate interface " +
                         interface_name);
            }
        }
    }

    void parse_members(bool methods) {
        const std::uint16_t count = reader_.read_u2();
        for (std::uint16_t i = 0U; i < count; ++i) {
            parse_member(methods);
        }
        if (methods) {
            result_.methods_validated = static_cast<std::size_t>(count);
        } else {
            result_.fields_validated = static_cast<std::size_t>(count);
        }
    }

    void parse_member(bool is_method) {
        const std::size_t flags_offset = reader_.absolute_offset();
        const std::uint16_t access_flags = reader_.read_u2();
        validate_member_flags(access_flags, is_method, flags_offset);

        const std::size_t name_offset = reader_.absolute_offset();
        const std::uint16_t name_index = reader_.read_u2();
        (void)require_utf8(name_index, name_offset, is_method ? "method name_index" : "field name_index");

        const std::size_t descriptor_offset = reader_.absolute_offset();
        const std::uint16_t descriptor_index = reader_.read_u2();
        (void)require_utf8(descriptor_index, descriptor_offset,
                           is_method ? "method descriptor_index" : "field descriptor_index");

        parse_attributes(reader_, is_method ? AttributeContext::method : AttributeContext::field,
                         nullptr);
    }

    void validate_member_flags(std::uint16_t access_flags, bool is_method,
                               std::size_t offset) const {
        const std::uint16_t allowed =
            is_method
                ? static_cast<std::uint16_t>(kAccPublic | kAccPrivate | kAccProtected |
                                             kAccStatic | kAccFinal | kAccSynchronized |
                                             kAccBridge | kAccVarargs | kAccNative |
                                             kAccAbstract | kAccStrictfp | kAccSynthetic)
                : static_cast<std::uint16_t>(kAccPublic | kAccPrivate | kAccProtected |
                                             kAccStatic | kAccFinal | kAccVolatile |
                                             kAccTransient | kAccSynthetic | kAccEnum);
        if ((access_flags & static_cast<std::uint16_t>(~allowed)) != 0U) {
            fail(ErrorCode::invalid_member_access_flags, offset,
                 "member access_flags contains unsupported bits");
        }
        const std::uint16_t visibility =
            static_cast<std::uint16_t>(access_flags &
                                       (kAccPublic | kAccPrivate | kAccProtected));
        if (visibility != 0U && visibility != kAccPublic && visibility != kAccPrivate &&
            visibility != kAccProtected) {
            fail(ErrorCode::invalid_member_access_flags, offset,
                 "member has conflicting visibility access_flags");
        }
        if (is_method) {
            if ((access_flags & kAccAbstract) != 0U &&
                (access_flags & (kAccPrivate | kAccStatic | kAccFinal |
                                 kAccSynchronized | kAccNative | kAccStrictfp)) != 0U) {
                fail(ErrorCode::invalid_member_access_flags, offset,
                     "abstract method has incompatible access_flags");
            }
        } else if ((access_flags & (kAccFinal | kAccVolatile)) ==
                   (kAccFinal | kAccVolatile)) {
            fail(ErrorCode::invalid_member_access_flags, offset,
                 "field cannot be both final and volatile");
        }
    }

    void parse_attributes(Reader& parent, AttributeContext context, const CodeInfo* code_info) {
        const std::uint16_t count = parent.read_u2();
        for (std::uint16_t i = 0U; i < count; ++i) {
            const std::size_t name_offset = parent.absolute_offset();
            const std::uint16_t name_index = parent.read_u2();
            const std::string name = require_utf8(name_index, name_offset, "attribute_name_index");
            const std::size_t length_offset = parent.absolute_offset();
            const std::uint32_t declared_length = parent.read_u4();
            const std::size_t attribute_start = parent.absolute_offset();
            const std::size_t length = static_cast<std::size_t>(declared_length);
            if (length > parent.remaining()) {
                fail(ErrorCode::invalid_attribute_length, length_offset,
                     "attribute '" + name + "' declares " + std::to_string(length) +
                         " bytes but only " + std::to_string(parent.remaining()) +
                         " remain in its container");
            }
            Reader attribute_reader(data_ + attribute_start, length, attribute_start);
            parse_attribute(name, attribute_reader, context, code_info);
            if (!attribute_reader.at_end()) {
                fail(ErrorCode::trailing_attribute_bytes, attribute_reader.absolute_offset(),
                     "attribute '" + name + "' has " +
                         std::to_string(attribute_reader.remaining()) +
                         " unconsumed trailing bytes");
            }
            parent.skip(length);
        }
    }

    void parse_attribute(const std::string& name, Reader& attribute,
                         AttributeContext context, const CodeInfo* code_info) {
        const std::size_t start = attribute.absolute_offset();
        if (name == "Code") {
            if (context != AttributeContext::method) {
                fail(ErrorCode::invalid_code_attribute, start,
                     "Code attribute is valid only inside a method");
            }
            parse_code_attribute(attribute);
        } else if (name == "Exceptions") {
            if (context != AttributeContext::method) {
                fail(ErrorCode::invalid_attribute, start,
                     "Exceptions attribute is valid only inside a method");
            }
            parse_exceptions_attribute(attribute);
        } else if (name == "ConstantValue") {
            if (context != AttributeContext::field &&
                context != AttributeContext::record_component) {
                fail(ErrorCode::invalid_attribute, start,
                     "ConstantValue attribute is valid only on a field");
            }
            parse_constant_value_attribute(attribute);
        } else if (name == "BootstrapMethods") {
            if (context != AttributeContext::class_file) {
                fail(ErrorCode::invalid_bootstrap_methods, start,
                     "BootstrapMethods attribute is valid only at class level");
            }
            parse_bootstrap_methods_attribute(attribute);
        } else if (name == "SourceFile") {
            if (context != AttributeContext::class_file) {
                fail(ErrorCode::invalid_attribute, start,
                     "SourceFile attribute is valid only at class level");
            }
            (void)require_utf8(attribute.read_u2(), start, "SourceFile.sourcefile_index");
        } else if (name == "Signature") {
            (void)require_utf8(attribute.read_u2(), start, "Signature.signature_index");
        } else if (name == "Synthetic" || name == "Deprecated") {
            if (!attribute.at_end()) {
                fail(ErrorCode::trailing_attribute_bytes, start,
                     "marker attribute '" + name + "' must have zero length");
            }
        } else if (name == "EnclosingMethod") {
            if (context != AttributeContext::class_file) {
                fail(ErrorCode::invalid_attribute, start,
                     "EnclosingMethod attribute is valid only at class level");
            }
            const std::uint16_t class_index = attribute.read_u2();
            (void)require_class(class_index, start, "EnclosingMethod.class_index");
            const std::uint16_t method_index = attribute.read_u2();
            if (method_index != 0U) {
                (void)require_constant(method_index, {12U}, start,
                                       "EnclosingMethod.method_index");
            }
        } else if (name == "InnerClasses") {
            if (context != AttributeContext::class_file) {
                fail(ErrorCode::invalid_attribute, start,
                     "InnerClasses attribute is valid only at class level");
            }
            parse_inner_classes_attribute(attribute);
        } else if (name == "NestHost") {
            if (context != AttributeContext::class_file) {
                fail(ErrorCode::invalid_attribute, start,
                     "NestHost attribute is valid only at class level");
            }
            (void)require_class(attribute.read_u2(), start, "NestHost.host_class_index");
        } else if (name == "NestMembers") {
            if (context != AttributeContext::class_file) {
                fail(ErrorCode::invalid_attribute, start,
                     "NestMembers attribute is valid only at class level");
            }
            parse_class_list_attribute(attribute, "NestMembers");
        } else if (name == "PermittedSubclasses") {
            if (context != AttributeContext::class_file) {
                fail(ErrorCode::invalid_attribute, start,
                     "PermittedSubclasses attribute is valid only at class level");
            }
            parse_class_list_attribute(attribute, "PermittedSubclasses");
        } else if (name == "ModuleMainClass") {
            if (context != AttributeContext::class_file) {
                fail(ErrorCode::invalid_attribute, start,
                     "ModuleMainClass attribute is valid only at class level");
            }
            (void)require_class(attribute.read_u2(), start, "ModuleMainClass.main_class_index");
        } else if (name == "ModulePackages") {
            if (context != AttributeContext::class_file) {
                fail(ErrorCode::invalid_attribute, start,
                     "ModulePackages attribute is valid only at class level");
            }
            parse_module_packages_attribute(attribute);
        } else if (name == "MethodParameters") {
            if (context != AttributeContext::method) {
                fail(ErrorCode::invalid_attribute, start,
                     "MethodParameters attribute is valid only inside a method");
            }
            parse_method_parameters_attribute(attribute);
        } else if (name == "LineNumberTable") {
            if (code_info == nullptr) {
                fail(ErrorCode::invalid_attribute, start,
                     "LineNumberTable is valid only inside a Code attribute");
            }
            parse_line_number_table(attribute, *code_info);
        } else if (name == "LocalVariableTable") {
            if (code_info == nullptr) {
                fail(ErrorCode::invalid_attribute, start,
                     "LocalVariableTable is valid only inside a Code attribute");
            }
            parse_local_variable_table(attribute, *code_info, false);
        } else if (name == "LocalVariableTypeTable") {
            if (code_info == nullptr) {
                fail(ErrorCode::invalid_attribute, start,
                     "LocalVariableTypeTable is valid only inside a Code attribute");
            }
            parse_local_variable_table(attribute, *code_info, true);
        } else if (name == "StackMapTable") {
            if (code_info == nullptr) {
                fail(ErrorCode::invalid_attribute, start,
                     "StackMapTable is valid only inside a Code attribute");
            }
            parse_stack_map_table(attribute, *code_info);
        } else if (name == "Record") {
            if (context != AttributeContext::class_file) {
                fail(ErrorCode::invalid_attribute, start,
                     "Record attribute is valid only at class level");
            }
            parse_record_attribute(attribute);
        } else {
            attribute.skip(attribute.remaining());
        }
    }

    ValidationOptions options_;
    const std::uint8_t* data_;
    std::size_t size_;
    Reader reader_;
    std::vector<ConstantPoolEntry> cp_entries_;
    std::vector<std::pair<std::uint16_t, std::size_t>> dynamic_constants_;
    bool bootstrap_methods_seen_ = false;
    std::uint16_t bootstrap_method_count_ = 0U;

    struct Summary {
        std::uint16_t major_version = 0;
        std::uint16_t minor_version = 0;
        std::uint16_t constant_pool_count = 0;
        std::size_t fields_validated = 0;
        std::size_t methods_validated = 0;
        std::size_t code_attributes_validated = 0;
    } result_;

    // Implemented below.
    void parse_code_attribute(Reader& attribute);
    void parse_exceptions_attribute(Reader& attribute);
    void parse_constant_value_attribute(Reader& attribute);
    void parse_bootstrap_methods_attribute(Reader& attribute);
    void parse_inner_classes_attribute(Reader& attribute);
    void parse_class_list_attribute(Reader& attribute, const std::string& role);
    void parse_module_packages_attribute(Reader& attribute);
    void parse_method_parameters_attribute(Reader& attribute);
    void parse_line_number_table(Reader& attribute, const CodeInfo& code_info);
    void parse_local_variable_table(Reader& attribute, const CodeInfo& code_info,
                                    bool type_table);
    void parse_stack_map_table(Reader& attribute, const CodeInfo& code_info);
    void parse_record_attribute(Reader& attribute);
    void validate_dynamic_bootstrap_references() const;
};

void Validator::parse_code_attribute(Reader& attribute) {
    const std::size_t code_attribute_offset = attribute.absolute_offset();
    const std::uint16_t max_stack = attribute.read_u2();
    const std::uint16_t max_locals = attribute.read_u2();
    if (max_stack > options_.max_stack_limit) {
        fail(ErrorCode::excessive_max_stack, code_attribute_offset,
             "Code.max_stack " + std::to_string(max_stack) +
                 " exceeds configured limit " + std::to_string(options_.max_stack_limit));
    }
    if (max_locals > options_.max_locals_limit) {
        fail(ErrorCode::excessive_max_locals, code_attribute_offset + 2U,
             "Code.max_locals " + std::to_string(max_locals) +
                 " exceeds configured limit " + std::to_string(options_.max_locals_limit));
    }

    const std::size_t code_length_offset = attribute.absolute_offset();
    const std::uint32_t raw_code_length = attribute.read_u4();
    const std::size_t code_length = static_cast<std::size_t>(raw_code_length);
    if (raw_code_length == 0U || raw_code_length >= 65536U) {
        fail(ErrorCode::invalid_code_length, code_length_offset,
             "Code.code_length must be in the range 1..65535");
    }
    if (code_length > options_.max_code_length_limit) {
        fail(ErrorCode::invalid_code_length, code_length_offset,
             "Code.code_length exceeds configured limit " +
                 std::to_string(options_.max_code_length_limit));
    }

    const std::size_t code_offset = attribute.absolute_offset();
    const std::vector<std::uint8_t> code =
        attribute.read_bytes(static_cast<std::size_t>(code_length));

    CodeInfo info;
    info.max_stack = max_stack;
    info.max_locals = max_locals;
    info.code_length = raw_code_length;
    info.instruction_starts.assign(code_length + 1U, false);
    info.opcodes.assign(code_length, 0U);

    struct PendingBranch {
        std::int64_t target;
        std::size_t bytecode_offset;
    };
    std::vector<PendingBranch> pending_branches;

    const auto fail_at = [&](ErrorCode error, std::size_t relative, std::string message) {
        fail(error, code_offset + relative, std::move(message));
    };

    const auto instruction_reference =
        [&](std::uint16_t index, std::initializer_list<std::uint8_t> tags,
            std::size_t relative, const std::string& role) {
            if (index == 0U || static_cast<std::size_t>(index) >= cp_entries_.size()) {
                fail_at(ErrorCode::invalid_bytecode_reference, relative,
                        role + " references out-of-range constant pool index " +
                            std::to_string(index));
            }
            const ConstantPoolEntry& entry = cp_entries_[static_cast<std::size_t>(index)];
            if (!entry.occupied || entry.placeholder) {
                fail_at(ErrorCode::invalid_bytecode_reference, relative,
                        role + " references a reserved constant pool slot");
            }
            bool matched = false;
            for (const std::uint8_t tag : tags) {
                if (entry.tag == tag) {
                    matched = true;
                    break;
                }
            }
            if (!matched) {
                fail_at(ErrorCode::invalid_bytecode_reference, relative,
                        role + " references constant pool entry #" +
                            std::to_string(index) + " with incompatible tag " +
                            std::to_string(entry.tag));
            }
        };

    const auto check_local = [&](std::uint16_t index, bool two_slots,
                                 std::size_t relative, const std::string& role) {
        const std::uint32_t width = two_slots ? 2U : 1U;
        const std::uint32_t last_slot = static_cast<std::uint32_t>(index) + width;
        if (last_slot > static_cast<std::uint32_t>(max_locals)) {
            fail_at(ErrorCode::invalid_local_index, relative,
                    role + " accesses local slot " + std::to_string(index) +
                        (two_slots ? ".." + std::to_string(index + 1U) : "") +
                        " but max_locals is " + std::to_string(max_locals));
        }
    };

    std::size_t pc = 0U;
    while (pc < code_length) {
        info.instruction_starts[pc] = true;
        info.opcodes[pc] = code[pc];
        const std::uint8_t opcode = code[pc];

        if (opcode == 0xAAU || opcode == 0xABU) {
            std::size_t cursor = pc + 1U;
            while ((cursor % 4U) != 0U) {
                if (cursor >= code_length) {
                    fail_at(ErrorCode::truncated_instruction, pc,
                            "switch instruction is truncated in its alignment padding");
                }
                if (code[cursor] != 0U) {
                    fail_at(ErrorCode::invalid_bytecode, cursor,
                            "switch alignment padding bytes must be zero");
                }
                ++cursor;
            }
            if (cursor + 4U > code_length) {
                fail_at(ErrorCode::truncated_instruction, pc,
                        "switch instruction is truncated before default offset");
            }
            const std::int32_t default_delta = read_code_s4(code, cursor);
            cursor += 4U;
            pending_branches.push_back(
                PendingBranch{static_cast<std::int64_t>(pc) +
                                  static_cast<std::int64_t>(default_delta),
                              pc});

            if (opcode == 0xAAU) {
                if (cursor + 8U > code_length) {
                    fail_at(ErrorCode::truncated_instruction, pc,
                            "tableswitch is truncated before low/high bounds");
                }
                const std::int32_t low = read_code_s4(code, cursor);
                const std::int32_t high = read_code_s4(code, cursor + 4U);
                cursor += 8U;
                if (high < low) {
                    fail_at(ErrorCode::invalid_bytecode, pc,
                            "tableswitch high bound must not be less than low bound");
                }
                const std::int64_t entry_count =
                    static_cast<std::int64_t>(high) - static_cast<std::int64_t>(low) + 1LL;
                const std::size_t remaining_bytes = code_length - cursor;
                if (entry_count > static_cast<std::int64_t>(remaining_bytes / 4U)) {
                    fail_at(ErrorCode::truncated_instruction, pc,
                            "tableswitch jump table exceeds the remaining code bytes");
                }
                for (std::int64_t i = 0; i < entry_count; ++i) {
                    const std::size_t target_position =
                        cursor + static_cast<std::size_t>(i) * 4U;
                    const std::int32_t delta = read_code_s4(code, target_position);
                    pending_branches.push_back(
                        PendingBranch{static_cast<std::int64_t>(pc) +
                                          static_cast<std::int64_t>(delta),
                                      pc});
                }
                pc = cursor + static_cast<std::size_t>(entry_count) * 4U;
            } else {
                if (cursor + 4U > code_length) {
                    fail_at(ErrorCode::truncated_instruction, pc,
                            "lookupswitch is truncated before match_pair_count");
                }
                const std::int32_t raw_pairs = read_code_s4(code, cursor);
                cursor += 4U;
                if (raw_pairs < 0) {
                    fail_at(ErrorCode::invalid_bytecode, pc,
                            "lookupswitch match_pair_count must be non-negative");
                }
                const std::int64_t pair_count = static_cast<std::int64_t>(raw_pairs);
                const std::size_t remaining_bytes = code_length - cursor;
                if (pair_count > static_cast<std::int64_t>(remaining_bytes / 8U)) {
                    fail_at(ErrorCode::truncated_instruction, pc,
                            "lookupswitch match table exceeds the remaining code bytes");
                }
                std::int32_t previous_key = 0;
                for (std::int64_t i = 0; i < pair_count; ++i) {
                    const std::size_t pair_position =
                        cursor + static_cast<std::size_t>(i) * 8U;
                    const std::int32_t key = read_code_s4(code, pair_position);
                    if (i > 0 && key <= previous_key) {
                        fail_at(ErrorCode::invalid_bytecode, pair_position,
                                "lookupswitch match keys must be strictly increasing");
                    }
                    previous_key = key;
                    const std::int32_t delta = read_code_s4(code, pair_position + 4U);
                    pending_branches.push_back(
                        PendingBranch{static_cast<std::int64_t>(pc) +
                                          static_cast<std::int64_t>(delta),
                                      pc});
                }
                pc = cursor + static_cast<std::size_t>(pair_count) * 8U;
            }
            continue;
        }

        if (opcode == 0xC4U) {
            if (pc + 2U > code_length) {
                fail_at(ErrorCode::truncated_instruction, pc,
                        "wide instruction is truncated before modified opcode");
            }
            const std::uint8_t modified = code[pc + 1U];
            const std::size_t instruction_length = modified == 0x84U ? 6U : 4U;
            if (pc + instruction_length > code_length) {
                fail_at(ErrorCode::truncated_instruction, pc,
                        "wide instruction is truncated in its operand");
            }
            const std::uint16_t local_index = read_code_u2(code, pc + 2U);
            bool recognized = true;
            switch (modified) {
                case 0x15U:
                case 0x17U:
                case 0x19U:
                case 0x36U:
                case 0x38U:
                case 0x3AU:
                case 0xA9U:
                case 0x84U:
                    check_local(local_index, false, pc, "wide local instruction");
                    break;
                case 0x16U:
                case 0x18U:
                case 0x37U:
                case 0x39U:
                    check_local(local_index, true, pc, "wide local instruction");
                    break;
                default:
                    recognized = false;
                    break;
            }
            if (!recognized) {
                fail_at(ErrorCode::invalid_bytecode, pc + 1U,
                        "wide prefix modifies an illegal opcode");
            }
            pc += instruction_length;
            continue;
        }

        const std::size_t instruction_length = fixed_instruction_length(opcode);
        if (instruction_length == 0U) {
            fail_at(ErrorCode::invalid_bytecode, pc,
                    "reserved or unsupported opcode 0x" + std::to_string(opcode));
        }
        if (pc + instruction_length > code_length) {
            fail_at(ErrorCode::truncated_instruction, pc,
                    "instruction extends past the end of the code array");
        }

        if (opcode >= 0x99U && opcode <= 0xA8U) {
            const std::int16_t delta = read_code_s2(code, pc + 1U);
            pending_branches.push_back(
                PendingBranch{static_cast<std::int64_t>(pc) +
                                  static_cast<std::int64_t>(delta),
                              pc});
        } else if (opcode == 0xC6U || opcode == 0xC7U) {
            const std::int16_t delta = read_code_s2(code, pc + 1U);
            pending_branches.push_back(
                PendingBranch{static_cast<std::int64_t>(pc) +
                                  static_cast<std::int64_t>(delta),
                              pc});
        } else if (opcode == 0xC8U || opcode == 0xC9U) {
            const std::int32_t delta = read_code_s4(code, pc + 1U);
            pending_branches.push_back(
                PendingBranch{static_cast<std::int64_t>(pc) +
                                  static_cast<std::int64_t>(delta),
                              pc});
        }

        if (opcode >= 0x15U && opcode <= 0x19U) {
            const std::uint16_t index = static_cast<std::uint16_t>(code[pc + 1U]);
            check_local(index, opcode == 0x16U || opcode == 0x18U, pc,
                        "local load instruction");
        } else if (opcode >= 0x36U && opcode <= 0x3AU) {
            const std::uint16_t index = static_cast<std::uint16_t>(code[pc + 1U]);
            check_local(index, opcode == 0x37U || opcode == 0x39U, pc,
                        "local store instruction");
        } else if (opcode == 0xA9U) {
            check_local(static_cast<std::uint16_t>(code[pc + 1U]), false, pc,
                        "ret instruction");
        } else if (opcode == 0x84U) {
            check_local(static_cast<std::uint16_t>(code[pc + 1U]), false, pc,
                        "iinc instruction");
        } else if (opcode >= 0x1AU && opcode <= 0x2DU) {
            std::uint16_t slot = 0U;
            bool two_slots = false;
            if (opcode <= 0x1DU) {
                slot = static_cast<std::uint16_t>(opcode - 0x1AU);
            } else if (opcode <= 0x21U) {
                slot = static_cast<std::uint16_t>(opcode - 0x1EU);
                two_slots = true;
            } else if (opcode <= 0x25U) {
                slot = static_cast<std::uint16_t>(opcode - 0x22U);
            } else if (opcode <= 0x29U) {
                slot = static_cast<std::uint16_t>(opcode - 0x26U);
                two_slots = true;
            } else {
                slot = static_cast<std::uint16_t>(opcode - 0x2AU);
            }
            check_local(slot, two_slots, pc, "implicit local load instruction");
        } else if (opcode >= 0x3BU && opcode <= 0x4EU) {
            std::uint16_t slot = 0U;
            bool two_slots = false;
            if (opcode <= 0x3EU) {
                slot = static_cast<std::uint16_t>(opcode - 0x3BU);
            } else if (opcode <= 0x42U) {
                slot = static_cast<std::uint16_t>(opcode - 0x3FU);
                two_slots = true;
            } else if (opcode <= 0x46U) {
                slot = static_cast<std::uint16_t>(opcode - 0x43U);
            } else if (opcode <= 0x4AU) {
                slot = static_cast<std::uint16_t>(opcode - 0x47U);
                two_slots = true;
            } else {
                slot = static_cast<std::uint16_t>(opcode - 0x4BU);
            }
            check_local(slot, two_slots, pc, "implicit local store instruction");
        }

        if (opcode == 0x12U || opcode == 0x13U) {
            const std::uint16_t index =
                opcode == 0x12U
                    ? static_cast<std::uint16_t>(code[pc + 1U])
                    : read_code_u2(code, pc + 1U);
            instruction_reference(index, {3U, 4U, 7U, 8U, 15U, 16U, 17U}, pc,
                                  "ldc instruction");
            const ConstantPoolEntry& entry = cp_entries_[static_cast<std::size_t>(index)];
            if (entry.tag == 17U) {
                const ConstantPoolEntry& nat =
                    cp_entries_[static_cast<std::size_t>(entry.second)];
                const ConstantPoolEntry& descriptor =
                    cp_entries_[static_cast<std::size_t>(nat.second)];
                if (!descriptor.occupied || descriptor.tag != 1U ||
                    is_two_slot_local_descriptor(descriptor.utf8)) {
                    fail_at(ErrorCode::invalid_bytecode_reference, pc,
                            "ldc cannot load a long/double CONSTANT_Dynamic");
                }
            }
        } else if (opcode == 0x14U) {
            const std::uint16_t index = read_code_u2(code, pc + 1U);
            instruction_reference(index, {5U, 6U, 17U}, pc, "ldc2_w instruction");
            const ConstantPoolEntry& entry = cp_entries_[static_cast<std::size_t>(index)];
            if (entry.tag == 17U) {
                const ConstantPoolEntry& nat =
                    cp_entries_[static_cast<std::size_t>(entry.second)];
                const ConstantPoolEntry& descriptor =
                    cp_entries_[static_cast<std::size_t>(nat.second)];
                if (!descriptor.occupied || descriptor.tag != 1U ||
                    !is_two_slot_local_descriptor(descriptor.utf8)) {
                    fail_at(ErrorCode::invalid_bytecode_reference, pc,
                            "ldc2_w requires a long/double CONSTANT_Dynamic");
                }
            }
        } else if (opcode >= 0xB2U && opcode <= 0xB5U) {
            instruction_reference(read_code_u2(code, pc + 1U), {9U}, pc,
                                  "field instruction");
        } else if (opcode == 0xB6U) {
            instruction_reference(read_code_u2(code, pc + 1U), {10U}, pc,
                                  "invokevirtual instruction");
        } else if (opcode == 0xB7U || opcode == 0xB8U) {
            instruction_reference(read_code_u2(code, pc + 1U), {10U, 11U}, pc,
                                  "invoke instruction");
        } else if (opcode == 0xB9U) {
            instruction_reference(read_code_u2(code, pc + 1U), {11U}, pc,
                                  "invokeinterface instruction");
            if (code[pc + 3U] == 0U) {
                fail_at(ErrorCode::invalid_bytecode, pc,
                        "invokeinterface count argument must be non-zero");
            }
            if (code[pc + 4U] != 0U) {
                fail_at(ErrorCode::invalid_bytecode, pc,
                        "invokeinterface reserved byte must be zero");
            }
        } else if (opcode == 0xBAU) {
            instruction_reference(read_code_u2(code, pc + 1U), {18U}, pc,
                                  "invokedynamic instruction");
            if (code[pc + 3U] != 0U || code[pc + 4U] != 0U) {
                fail_at(ErrorCode::invalid_bytecode, pc,
                        "invokedynamic reserved bytes must be zero");
            }
        } else if (opcode == 0xBBU) {
            instruction_reference(read_code_u2(code, pc + 1U), {7U}, pc,
                                  "new instruction");
        } else if (opcode == 0xBCU) {
            const std::uint8_t array_type = code[pc + 1U];
            if (array_type < 4U || array_type > 11U) {
                fail_at(ErrorCode::invalid_bytecode, pc,
                        "newarray atype must be in the range 4..11");
            }
        } else if (opcode == 0xBDU) {
            instruction_reference(read_code_u2(code, pc + 1U), {7U}, pc,
                                  "anewarray instruction");
        } else if (opcode == 0xC0U || opcode == 0xC1U) {
            instruction_reference(read_code_u2(code, pc + 1U), {7U}, pc,
                                  "type instruction");
        } else if (opcode == 0xC5U) {
            instruction_reference(read_code_u2(code, pc + 1U), {7U}, pc,
                                  "multianewarray instruction");
            if (code[pc + 3U] == 0U) {
                fail_at(ErrorCode::invalid_bytecode, pc,
                        "multianewarray dimensions must be non-zero");
            }
        }

        pc += instruction_length;
    }
    if (pc != code_length) {
        fail_at(ErrorCode::truncated_instruction, pc,
                "instruction decoding did not end exactly at code_length");
    }

    for (const PendingBranch& branch : pending_branches) {
        if (branch.target < 0 ||
            branch.target >= static_cast<std::int64_t>(code_length) ||
            !info.is_instruction_start(static_cast<std::uint32_t>(branch.target))) {
            fail_at(ErrorCode::invalid_branch_target, branch.bytecode_offset,
                    "branch target " + std::to_string(branch.target) +
                        " is not an instruction start within the code array");
        }
    }

    const std::uint16_t exception_count = attribute.read_u2();
    for (std::uint16_t i = 0U; i < exception_count; ++i) {
        const std::size_t entry_offset = attribute.absolute_offset();
        const std::uint16_t start_pc = attribute.read_u2();
        const std::uint16_t end_pc = attribute.read_u2();
        const std::uint16_t handler_pc = attribute.read_u2();
        const std::uint16_t catch_type = attribute.read_u2();
        const std::uint32_t start = static_cast<std::uint32_t>(start_pc);
        const std::uint32_t end = static_cast<std::uint32_t>(end_pc);
        const std::uint32_t handler = static_cast<std::uint32_t>(handler_pc);
        if (start >= end || end > raw_code_length) {
            fail(ErrorCode::invalid_exception_table, entry_offset,
                 "exception table requires start_pc < end_pc <= code_length");
        }
        if (!info.is_instruction_start(start) || !info.is_boundary(end) ||
            !info.is_instruction_start(handler)) {
            fail(ErrorCode::invalid_exception_table, entry_offset,
                 "exception table start_pc/end_pc/handler_pc must be instruction boundaries");
        }
        if (catch_type != 0U) {
            (void)require_class(catch_type, entry_offset + 6U,
                                "exception table catch_type");
        }
    }

    parse_attributes(attribute, AttributeContext::code, &info);
    ++result_.code_attributes_validated;
}

void Validator::parse_exceptions_attribute(Reader& attribute) {
    const std::uint16_t count = attribute.read_u2();
    for (std::uint16_t i = 0U; i < count; ++i) {
        const std::size_t offset = attribute.absolute_offset();
        (void)require_class(attribute.read_u2(), offset, "Exceptions table entry");
    }
}

void Validator::parse_constant_value_attribute(Reader& attribute) {
    const std::size_t offset = attribute.absolute_offset();
    const std::uint16_t index = attribute.read_u2();
    const ConstantPoolEntry& entry = constant(index, offset, "ConstantValue.constantvalue_index");
    if (entry.tag != 3U && entry.tag != 4U && entry.tag != 5U && entry.tag != 6U &&
        entry.tag != 8U) {
        fail(ErrorCode::invalid_constant_value, offset,
             "ConstantValue must reference Integer, Float, Long, Double, or String");
    }
}

void Validator::parse_bootstrap_methods_attribute(Reader& attribute) {
    if (bootstrap_methods_seen_) {
        fail(ErrorCode::invalid_bootstrap_methods, attribute.absolute_offset(),
             "BootstrapMethods attribute must not appear more than once");
    }
    bootstrap_methods_seen_ = true;
    const std::uint16_t count = attribute.read_u2();
    bootstrap_method_count_ = count;
    for (std::uint16_t i = 0U; i < count; ++i) {
        const std::size_t method_offset = attribute.absolute_offset();
        (void)require_constant(attribute.read_u2(), {15U}, method_offset,
                               "BootstrapMethods.bootstrap_method_ref");
        const std::uint16_t argument_count = attribute.read_u2();
        for (std::uint16_t j = 0U; j < argument_count; ++j) {
            const std::size_t argument_offset = attribute.absolute_offset();
            (void)require_constant(attribute.read_u2(), {3U, 4U, 5U, 6U, 7U, 8U, 15U, 16U, 17U},
                                   argument_offset,
                                   "BootstrapMethods static argument");
        }
    }
}

void Validator::validate_dynamic_bootstrap_references() const {
    for (const std::pair<std::uint16_t, std::size_t>& dynamic : dynamic_constants_) {
        if (!bootstrap_methods_seen_ || dynamic.first >= bootstrap_method_count_) {
            fail(ErrorCode::invalid_bootstrap_methods, dynamic.second,
                 "dynamic constant bootstrap_method_attr_index " +
                     std::to_string(dynamic.first) + " is outside BootstrapMethods");
        }
    }
}

void Validator::parse_inner_classes_attribute(Reader& attribute) {
    const std::uint16_t count = attribute.read_u2();
    for (std::uint16_t i = 0U; i < count; ++i) {
        const std::size_t entry_offset = attribute.absolute_offset();
        const std::uint16_t inner_class_info = attribute.read_u2();
        const std::uint16_t outer_class_info = attribute.read_u2();
        const std::uint16_t inner_name = attribute.read_u2();
        (void)attribute.read_u2();
        if (inner_class_info != 0U) {
            (void)require_class(inner_class_info, entry_offset,
                                "InnerClasses.inner_class_info_index");
        }
        if (outer_class_info != 0U) {
            (void)require_class(outer_class_info, entry_offset + 2U,
                                "InnerClasses.outer_class_info_index");
        }
        if (inner_name != 0U) {
            (void)require_utf8(inner_name, entry_offset + 4U,
                               "InnerClasses.inner_name_index");
        }
    }
}

void Validator::parse_class_list_attribute(Reader& attribute, const std::string& role) {
    const std::uint16_t count = attribute.read_u2();
    for (std::uint16_t i = 0U; i < count; ++i) {
        const std::size_t offset = attribute.absolute_offset();
        (void)require_class(attribute.read_u2(), offset, role + " table entry");
    }
}

void Validator::parse_module_packages_attribute(Reader& attribute) {
    const std::uint16_t count = attribute.read_u2();
    for (std::uint16_t i = 0U; i < count; ++i) {
        const std::size_t offset = attribute.absolute_offset();
        (void)require_constant(attribute.read_u2(), {20U}, offset,
                               "ModulePackages.package_index");
    }
}

void Validator::parse_method_parameters_attribute(Reader& attribute) {
    const std::uint8_t count = attribute.read_u1();
    for (std::uint8_t i = 0U; i < count; ++i) {
        const std::size_t entry_offset = attribute.absolute_offset();
        const std::uint16_t name_index = attribute.read_u2();
        const std::uint16_t flags = attribute.read_u2();
        if (name_index != 0U) {
            (void)require_utf8(name_index, entry_offset, "MethodParameters.name_index");
        }
        constexpr std::uint16_t kAllowedParameterFlags =
            kAccFinal | kAccSynthetic | kAccMandated;
        if ((flags & static_cast<std::uint16_t>(~kAllowedParameterFlags)) != 0U) {
            fail(ErrorCode::invalid_attribute, entry_offset + 2U,
                 "MethodParameters.access_flags contains unsupported bits");
        }
    }
}

void Validator::parse_line_number_table(Reader& attribute, const CodeInfo& code_info) {
    const std::uint16_t count = attribute.read_u2();
    for (std::uint16_t i = 0U; i < count; ++i) {
        const std::size_t entry_offset = attribute.absolute_offset();
        const std::uint16_t start_pc = attribute.read_u2();
        (void)attribute.read_u2();
        if (!code_info.is_instruction_start(static_cast<std::uint32_t>(start_pc))) {
            fail(ErrorCode::invalid_attribute, entry_offset,
                 "LineNumberTable.start_pc must be an instruction boundary");
        }
    }
}

void Validator::parse_local_variable_table(Reader& attribute, const CodeInfo& code_info,
                                           bool type_table) {
    const std::uint16_t count = attribute.read_u2();
    for (std::uint16_t i = 0U; i < count; ++i) {
        const std::size_t entry_offset = attribute.absolute_offset();
        const std::uint16_t start_pc = attribute.read_u2();
        const std::uint16_t length = attribute.read_u2();
        const std::uint16_t name_index = attribute.read_u2();
        const std::uint16_t descriptor_index = attribute.read_u2();
        (void)require_utf8(name_index, entry_offset + 4U,
                           type_table ? "LocalVariableTypeTable.name_index"
                                      : "LocalVariableTable.name_index");
        const std::string descriptor =
            require_utf8(descriptor_index, entry_offset + 6U,
                         type_table ? "LocalVariableTypeTable.signature_index"
                                    : "LocalVariableTable.descriptor_index");
        const std::uint16_t index = attribute.read_u2();

        const std::uint32_t start = static_cast<std::uint32_t>(start_pc);
        const std::uint32_t end = start + static_cast<std::uint32_t>(length);
        if (!code_info.is_instruction_start(start) || end > code_info.code_length ||
            !code_info.is_boundary(end)) {
            fail(ErrorCode::invalid_attribute, entry_offset,
                 "local variable table start/length does not describe a code boundary range");
        }
        const bool two_slots = is_two_slot_local_descriptor(descriptor);
        const std::uint32_t required_slots = two_slots ? 2U : 1U;
        if (static_cast<std::uint32_t>(index) + required_slots >
            static_cast<std::uint32_t>(code_info.max_locals)) {
            fail(ErrorCode::invalid_local_index, entry_offset + 8U,
                 "local variable table index exceeds Code.max_locals");
        }
    }
}

void Validator::parse_stack_map_table(Reader& attribute, const CodeInfo& code_info) {
    const std::uint16_t count = attribute.read_u2();
    std::int64_t previous_offset = -1;

    const auto parse_verification_type = [&]() {
        const std::size_t entry_offset = attribute.absolute_offset();
        const std::uint8_t tag = attribute.read_u1();
        if (tag <= 6U) {
            return;
        }
        if (tag == 7U) {
            (void)require_class(attribute.read_u2(), entry_offset,
                                "StackMapTable Object_variable_info");
            return;
        }
        if (tag == 8U) {
            const std::uint16_t new_offset = attribute.read_u2();
            if (!code_info.is_instruction_start(static_cast<std::uint32_t>(new_offset)) ||
                code_info.opcodes[static_cast<std::size_t>(new_offset)] != 0xBBU) {
                fail(ErrorCode::invalid_stack_map_table, entry_offset,
                     "StackMapTable uninitialized offset must point to a new instruction");
            }
            return;
        }
        fail(ErrorCode::invalid_stack_map_table, entry_offset,
             "invalid StackMapTable verification_type_info tag");
    };

    for (std::uint16_t i = 0U; i < count; ++i) {
        const std::size_t frame_offset = attribute.absolute_offset();
        const std::uint8_t frame_type = attribute.read_u1();
        std::int64_t offset_delta = 0;
        if (frame_type <= 63U) {
            offset_delta = static_cast<std::int64_t>(frame_type);
        } else if (frame_type <= 127U) {
            offset_delta = static_cast<std::int64_t>(frame_type) - 64LL;
            parse_verification_type();
        } else if (frame_type == 247U) {
            offset_delta = static_cast<std::int64_t>(attribute.read_u2());
            parse_verification_type();
        } else if (frame_type >= 248U && frame_type <= 250U) {
            offset_delta = static_cast<std::int64_t>(attribute.read_u2());
        } else if (frame_type == 251U) {
            offset_delta = static_cast<std::int64_t>(attribute.read_u2());
        } else if (frame_type >= 252U && frame_type <= 254U) {
            offset_delta = static_cast<std::int64_t>(attribute.read_u2());
            const std::uint8_t appended = static_cast<std::uint8_t>(frame_type - 251U);
            for (std::uint8_t j = 0U; j < appended; ++j) {
                parse_verification_type();
            }
        } else if (frame_type == 255U) {
            offset_delta = static_cast<std::int64_t>(attribute.read_u2());
            const std::uint16_t local_count = attribute.read_u2();
            for (std::uint16_t j = 0U; j < local_count; ++j) {
                parse_verification_type();
            }
            const std::uint16_t stack_count = attribute.read_u2();
            for (std::uint16_t j = 0U; j < stack_count; ++j) {
                parse_verification_type();
            }
        } else {
            fail(ErrorCode::invalid_stack_map_table, frame_offset,
                 "reserved StackMapTable frame_type");
        }

        const std::int64_t absolute = previous_offset + offset_delta + 1LL;
        if (absolute < 0 ||
            absolute >= static_cast<std::int64_t>(code_info.code_length) ||
            !code_info.is_instruction_start(static_cast<std::uint32_t>(absolute))) {
            fail(ErrorCode::invalid_stack_map_table, frame_offset,
                 "StackMapTable frame offset is not an instruction boundary");
        }
        previous_offset = absolute;
    }
}

void Validator::parse_record_attribute(Reader& attribute) {
    const std::uint16_t count = attribute.read_u2();
    for (std::uint16_t i = 0U; i < count; ++i) {
        const std::size_t component_offset = attribute.absolute_offset();
        (void)require_utf8(attribute.read_u2(), component_offset,
                           "Record component name_index");
        (void)require_utf8(attribute.read_u2(), component_offset + 2U,
                           "Record component descriptor_index");
        parse_attributes(attribute, AttributeContext::record_component, nullptr);
    }
}

}  // namespace

ValidationResult validate_class(const std::uint8_t* data, std::size_t size,
                                const ValidationOptions& options) {
    try {
        return Validator(data, size, options).run();
    } catch (const ParseError& error) {
        ValidationResult result;
        result.valid = false;
        result.diagnostics.push_back(Diagnostic{error.code, error.offset, error.message});
        return result;
    }
}

ValidationResult validate_class(const std::vector<std::uint8_t>& data,
                                const ValidationOptions& options) {
    return validate_class(data.data(), data.size(), options);
}

ValidationResult validate_class_file(const std::string& path,
                                     const ValidationOptions& options) {
    std::ifstream input(path, std::ios::binary);
    if (!input) {
        ValidationResult result;
        result.diagnostics.push_back(
            Diagnostic{ErrorCode::io_error, 0, "cannot open class file: " + path});
        return result;
    }

    input.seekg(0, std::ios::end);
    const std::streampos end_position = input.tellg();
    if (end_position < std::streampos(0)) {
        ValidationResult result;
        result.diagnostics.push_back(
            Diagnostic{ErrorCode::io_error, 0, "cannot determine class file size: " + path});
        return result;
    }
    const std::streamoff file_size = static_cast<std::streamoff>(end_position);
    if (static_cast<std::uintmax_t>(file_size) >
        static_cast<std::uintmax_t>(options.max_file_size)) {
        ValidationResult result;
        result.diagnostics.push_back(
            Diagnostic{ErrorCode::input_too_large, 0, "class file exceeds configured size limit"});
        return result;
    }

    std::vector<std::uint8_t> data(static_cast<std::size_t>(file_size));
    input.seekg(0, std::ios::beg);
    if (!data.empty()) {
        input.read(reinterpret_cast<char*>(data.data()),
                   static_cast<std::streamsize>(data.size()));
    }
    if (!input && !data.empty()) {
        ValidationResult result;
        result.diagnostics.push_back(
            Diagnostic{ErrorCode::io_error, 0, "failed while reading class file: " + path});
        return result;
    }
    return validate_class(data, options);
}

}  // namespace classguard
