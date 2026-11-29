#ifndef SELINUX_GUARD_POLICY_HPP
#define SELINUX_GUARD_POLICY_HPP

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace selinux_guard {

inline constexpr std::uint32_t kPolicyMagic = 0xF97CFF8CU;
inline constexpr std::uint32_t kPolicyVersionMin = 30U;
inline constexpr std::uint32_t kPolicyVersionMax = 33U;
inline constexpr std::uint32_t kKnownConfigFlags = 0x000000C3U;

inline constexpr std::uint16_t kAvtabAllowed = 0x0001U;
inline constexpr std::uint16_t kAvtabAuditAllow = 0x0002U;
inline constexpr std::uint16_t kAvtabAuditDeny = 0x0004U;
inline constexpr std::uint16_t kAvtabTransition = 0x0010U;
inline constexpr std::uint16_t kAvtabChange = 0x0020U;
inline constexpr std::uint16_t kAvtabMember = 0x0040U;
inline constexpr std::uint16_t kAvtabType = 0x0080U;
inline constexpr std::uint16_t kAvtabXpermsAllowed = 0x0100U;
inline constexpr std::uint16_t kAvtabXpermsAuditAllow = 0x0200U;
inline constexpr std::uint16_t kAvtabXpermsDontAudit = 0x0400U;
inline constexpr std::uint16_t kAvtabEnabled = 0x8000U;
inline constexpr std::uint16_t kKnownAvtabFlags = 0x87F7U;

inline constexpr std::uint32_t kTypeFlavorType = 0U;
inline constexpr std::uint32_t kTypeFlavorAttribute = 1U;
inline constexpr std::uint32_t kTypeFlavorAlias = 2U;

enum class ErrorCode {
    none = 0,
    truncated_payload,
    bad_magic,
    bad_policy_identifier,
    unsupported_version,
    invalid_configuration,
    malformed_payload,
    trailing_data,
    excessive_allocation
};

inline const char *to_string(ErrorCode code) noexcept
{
    switch (code) {
    case ErrorCode::none:
        return "none";
    case ErrorCode::truncated_payload:
        return "truncated payload";
    case ErrorCode::bad_magic:
        return "bad magic";
    case ErrorCode::bad_policy_identifier:
        return "bad policy identifier";
    case ErrorCode::unsupported_version:
        return "unsupported policy version";
    case ErrorCode::invalid_configuration:
        return "invalid configuration flags";
    case ErrorCode::malformed_payload:
        return "malformed payload";
    case ErrorCode::trailing_data:
        return "trailing data";
    case ErrorCode::excessive_allocation:
        return "excessive allocation";
    }
    return "unknown";
}

struct ParseError {
    ErrorCode code = ErrorCode::none;
    std::size_t offset = 0U;
    std::string message;

    std::string describe() const
    {
        std::string text = to_string(code);
        text += " at byte ";
        text += std::to_string(offset);
        if (!message.empty()) {
            text += ": ";
            text += message;
        }
        return text;
    }
};

template <typename T>
class Result {
public:
    static Result success(T value)
    {
        Result result;
        result.value_.emplace(std::move(value));
        return result;
    }

    static Result failure(ParseError error)
    {
        Result result;
        result.error_ = std::move(error);
        return result;
    }

    bool has_value() const noexcept
    {
        return value_.has_value();
    }

    explicit operator bool() const noexcept
    {
        return has_value();
    }

    const T &value() const
    {
        if (!value_) {
            throw std::logic_error("Result does not contain a value: " + error_.describe());
        }
        return *value_;
    }

    T &value()
    {
        if (!value_) {
            throw std::logic_error("Result does not contain a value: " + error_.describe());
        }
        return *value_;
    }

    const T &operator*() const
    {
        return value();
    }

    T &operator*()
    {
        return value();
    }

    const T *operator->() const
    {
        return &value();
    }

    T *operator->()
    {
        return &value();
    }

    const ParseError &error() const noexcept
    {
        return error_;
    }

private:
    std::optional<T> value_;
    ParseError error_;
};

struct ByteView {
    const std::uint8_t *data = nullptr;
    std::size_t size = 0U;

    constexpr ByteView() noexcept = default;

    constexpr ByteView(const std::uint8_t *bytes, std::size_t length) noexcept
        : data(bytes), size(length)
    {
    }

    ByteView(const std::vector<std::uint8_t> &bytes) noexcept
        : data(bytes.data()), size(bytes.size())
    {
    }

    ByteView(const std::string &bytes) noexcept
        : data(reinterpret_cast<const std::uint8_t *>(bytes.data())), size(bytes.size())
    {
    }

    template <std::size_t N>
    constexpr ByteView(const std::array<std::uint8_t, N> &bytes) noexcept
        : data(bytes.data()), size(N)
    {
    }
};

struct PermissionSymbol {
    std::string name;
    std::uint32_t value = 0U;
    std::uint32_t mask = 0U;
};

struct ObjectClass {
    std::string name;
    std::uint32_t value = 0U;
    std::string common_name;
    std::vector<PermissionSymbol> permissions;
};

struct CommonPermissionClass {
    std::string name;
    std::uint32_t value = 0U;
    std::vector<PermissionSymbol> permissions;
};

struct TypeSymbol {
    std::string name;
    std::uint32_t value = 0U;
    std::uint32_t primary = 0U;
    std::uint32_t flavor = kTypeFlavorType;
};

struct TypeAttribute {
    std::string name;
    std::uint32_t value = 0U;
    std::uint32_t primary = 0U;
    std::uint32_t flavor = kTypeFlavorAttribute;
    std::vector<std::uint32_t> members;
};

struct RoleSymbol {
    std::string name;
    std::uint32_t value = 0U;
    std::vector<std::uint32_t> types;
    std::vector<std::uint32_t> dominates;
};

struct UserSymbol {
    std::string name;
    std::uint32_t value = 0U;
    std::vector<std::uint32_t> roles;
};

struct BooleanSymbol {
    std::string name;
    std::uint32_t value = 0U;
    bool state = false;
};

struct AvRule {
    std::uint16_t source_type = 0U;
    std::uint16_t target_type = 0U;
    std::uint16_t target_class = 0U;
    std::uint16_t specified = 0U;
    std::uint32_t permissions = 0U;
    std::uint32_t transition_type = 0U;
    std::array<std::uint64_t, 4U> extended_permissions{};
    std::uint8_t extended_specified = 0U;
    std::uint8_t extended_driver = 0U;
    bool has_transition_type = false;
    bool has_extended_permissions = false;
    bool conditional = false;
    bool condition_branch = false;
    std::size_t conditional_index = 0U;
    std::size_t offset = 0U;

    bool is_allowed() const noexcept
    {
        return (specified & kAvtabAllowed) != 0U;
    }

    bool is_xperms_allowed() const noexcept
    {
        return (specified & kAvtabXpermsAllowed) != 0U;
    }

    bool is_type_transition() const noexcept
    {
        return (specified & kAvtabTransition) != 0U;
    }
};

enum class CondOp : std::uint32_t {
    boolean = 1U,
    logical_not = 2U,
    logical_and = 3U,
    logical_or = 4U
};

struct CondExpr {
    CondOp op = CondOp::boolean;
    std::uint32_t boolean_id = 0U;
    std::vector<CondExpr> operands;
};

struct Conditional {
    std::uint32_t current_state = 0U;
    CondExpr expression;
    std::vector<AvRule> true_rules;
    std::vector<AvRule> false_rules;
};

struct FilenameTransition {
    std::uint32_t source_type = 0U;
    std::uint32_t target_type = 0U;
    std::uint32_t target_class = 0U;
    std::uint32_t result_type = 0U;
    std::string name;
};

namespace detail {

class BinaryReader {
public:
    explicit BinaryReader(ByteView view) noexcept
        : view_(view)
    {
    }

    bool read_u8(std::uint8_t &value)
    {
        if (remaining() < 1U) {
            return fail_truncated(1U);
        }
        value = view_.data[position_];
        ++position_;
        return true;
    }

    bool read_u16(std::uint16_t &value)
    {
        if (remaining() < 2U) {
            return fail_truncated(2U);
        }
        const std::uint16_t lo = static_cast<std::uint16_t>(view_.data[position_]);
        const std::uint16_t hi = static_cast<std::uint16_t>(view_.data[position_ + 1U]);
        value = static_cast<std::uint16_t>(lo | static_cast<std::uint16_t>(hi << 8U));
        position_ += 2U;
        return true;
    }

    bool read_u32(std::uint32_t &value)
    {
        if (remaining() < 4U) {
            return fail_truncated(4U);
        }
        const std::uint32_t b0 = static_cast<std::uint32_t>(view_.data[position_]);
        const std::uint32_t b1 = static_cast<std::uint32_t>(view_.data[position_ + 1U]);
        const std::uint32_t b2 = static_cast<std::uint32_t>(view_.data[position_ + 2U]);
        const std::uint32_t b3 = static_cast<std::uint32_t>(view_.data[position_ + 3U]);
        value = b0 | (b1 << 8U) | (b2 << 16U) | (b3 << 24U);
        position_ += 4U;
        return true;
    }

    bool read_u64(std::uint64_t &value)
    {
        std::uint32_t low = 0U;
        std::uint32_t high = 0U;
        if (!read_u32(low) || !read_u32(high)) {
            return false;
        }
        value = static_cast<std::uint64_t>(low) |
                (static_cast<std::uint64_t>(high) << 32U);
        return true;
    }

    bool read_raw(std::size_t length, const std::uint8_t *&bytes)
    {
        if (remaining() < length) {
            return fail_truncated(length);
        }
        bytes = view_.data + position_;
        position_ += length;
        return true;
    }

    bool read_string(std::string &text, bool allow_empty, std::string_view what)
    {
        std::uint32_t length = 0U;
        if (!read_u32(length)) {
            return false;
        }
        if (length > kMaxStringLength) {
            return fail(ErrorCode::excessive_allocation, std::string(what) + " string is too long");
        }
        if (length == 0U) {
            if (!allow_empty) {
                return fail(ErrorCode::malformed_payload, std::string(what) + " string is empty");
            }
            text.clear();
            return true;
        }
        if (remaining() < static_cast<std::size_t>(length)) {
            return fail_truncated(static_cast<std::size_t>(length));
        }
        const std::uint8_t *bytes = nullptr;
        if (!read_raw(static_cast<std::size_t>(length), bytes)) {
            return false;
        }
        std::size_t used = static_cast<std::size_t>(length);
        if (used > 0U && bytes[used - 1U] == 0U) {
            --used;
        }
        text.assign(reinterpret_cast<const char *>(bytes), used);
        if (text.empty() && !allow_empty) {
            return fail(ErrorCode::malformed_payload, std::string(what) + " string is empty");
        }
        if (text.find('\0') != std::string::npos) {
            return fail(ErrorCode::malformed_payload, std::string(what) + " string contains NUL");
        }
        return true;
    }

    bool read_ebitmap(std::vector<std::uint32_t> &ids, std::string_view what)
    {
        std::uint32_t mapsize = 0U;
        std::uint32_t highbit = 0U;
        std::uint32_t count = 0U;
        if (!read_u32(mapsize) || !read_u32(highbit) || !read_u32(count)) {
            return false;
        }
        if (mapsize == 0U || mapsize > 64U) {
            return fail(ErrorCode::malformed_payload, std::string(what) + " bitmap map size is invalid");
        }
        if (count > kMaxBitmapNodes) {
            return fail(ErrorCode::excessive_allocation, std::string(what) + " bitmap has too many nodes");
        }
        if (static_cast<std::size_t>(count) > remaining() / 12U) {
            return fail_truncated(static_cast<std::size_t>(count) * 12U);
        }
        if (count == 0U && highbit != 0U) {
            return fail(ErrorCode::malformed_payload, std::string(what) + " bitmap has highbit without nodes");
        }
        ids.clear();
        bool saw_any = false;
        std::uint32_t last_startbit = 0U;
        for (std::uint32_t i = 0U; i < count; ++i) {
            std::uint32_t startbit = 0U;
            std::uint64_t map = 0U;
            if (!read_u32(startbit) || !read_u64(map)) {
                return false;
            }
            if (i != 0U && startbit <= last_startbit) {
                return fail(ErrorCode::malformed_payload, std::string(what) + " bitmap nodes are not ordered");
            }
            for (std::uint32_t bit = 0U; bit < mapsize; ++bit) {
                if ((map & (std::uint64_t{1U} << bit)) == 0U) {
                    continue;
                }
                const std::uint64_t absolute = static_cast<std::uint64_t>(startbit) + bit;
                if (absolute >= std::numeric_limits<std::uint32_t>::max()) {
                    return fail(ErrorCode::malformed_payload, std::string(what) + " bitmap bit exceeds id range");
                }
                ids.push_back(static_cast<std::uint32_t>(absolute + 1U));
                saw_any = true;
            }
            last_startbit = startbit;
        }
        if (!saw_any && count != 0U) {
            return fail(ErrorCode::malformed_payload, std::string(what) + " bitmap has no set bits");
        }
        return true;
    }

    bool fail(ErrorCode code, std::string message)
    {
        if (error_.code == ErrorCode::none) {
            error_.code = code;
            error_.offset = position_;
            error_.message = std::move(message);
        }
        return false;
    }

    bool fail_truncated(std::size_t needed)
    {
        std::string message = "need ";
        message += std::to_string(needed);
        message += " byte(s), have ";
        message += std::to_string(remaining());
        return fail(ErrorCode::truncated_payload, std::move(message));
    }

    std::size_t position() const noexcept
    {
        return position_;
    }

    std::size_t remaining() const noexcept
    {
        return view_.size - position_;
    }

    const ParseError &error() const noexcept
    {
        return error_;
    }

private:
    static constexpr std::uint32_t kMaxStringLength = 1U << 20U;
    static constexpr std::uint32_t kMaxBitmapNodes = 1U << 20U;

    ByteView view_;
    std::size_t position_ = 0U;
    ParseError error_;
};

class PolicyParser;

} // namespace detail

class Policy {
public:
    static Result<Policy> parse(ByteView payload);

    std::uint32_t version() const noexcept
    {
        return version_;
    }

    std::uint32_t configuration_flags() const noexcept
    {
        return configuration_flags_;
    }

    const std::vector<ObjectClass> &object_classes() const noexcept
    {
        return object_classes_;
    }

    const std::vector<CommonPermissionClass> &common_permissions() const noexcept
    {
        return common_permissions_;
    }

    const std::vector<TypeSymbol> &types() const noexcept
    {
        return types_;
    }

    const std::vector<TypeAttribute> &type_attributes() const noexcept
    {
        return type_attributes_;
    }

    const std::vector<RoleSymbol> &roles() const noexcept
    {
        return roles_;
    }

    const std::vector<UserSymbol> &users() const noexcept
    {
        return users_;
    }

    const std::vector<BooleanSymbol> &booleans() const noexcept
    {
        return booleans_;
    }

    const std::vector<AvRule> &avtab_rules() const noexcept
    {
        return avtab_rules_;
    }

    const std::vector<Conditional> &conditionals() const noexcept
    {
        return conditionals_;
    }

    const std::vector<FilenameTransition> &filename_transitions() const noexcept
    {
        return filename_transitions_;
    }

    const ObjectClass *find_object_class(std::string_view name) const noexcept;
    const ObjectClass *find_object_class(std::uint32_t value) const noexcept;
    const CommonPermissionClass *find_common_permission(std::string_view name) const noexcept;
    const TypeSymbol *find_type(std::string_view name) const noexcept;
    const TypeSymbol *find_type(std::uint32_t value) const noexcept;
    const TypeAttribute *find_type_attribute(std::string_view name) const noexcept;
    const TypeAttribute *find_type_attribute(std::uint32_t value) const noexcept;
    const RoleSymbol *find_role(std::string_view name) const noexcept;
    const RoleSymbol *find_role(std::uint32_t value) const noexcept;
    const UserSymbol *find_user(std::string_view name) const noexcept;
    const UserSymbol *find_user(std::uint32_t value) const noexcept;
    const BooleanSymbol *find_boolean(std::string_view name) const noexcept;
    const BooleanSymbol *find_boolean(std::uint32_t value) const noexcept;

    std::string class_name(std::uint32_t value) const;
    std::string permission_name(const ObjectClass &object_class, std::uint32_t mask) const;
    std::vector<std::string> permission_names(const ObjectClass &object_class, std::uint32_t mask) const;
    std::uint32_t permission_mask(const ObjectClass &object_class, std::string_view permission) const noexcept;
    std::uint32_t all_permission_mask(const ObjectClass &object_class) const noexcept;

    std::string type_name(std::uint32_t value) const;
    bool is_attribute(std::uint32_t value) const noexcept;
    bool is_attribute(std::string_view name) const noexcept;
    std::vector<std::uint32_t> expand_type(std::uint32_t value) const;
    std::vector<std::uint32_t> expand_type_name(std::string_view name) const;
    std::vector<std::string> expand_type_names(std::uint32_t value) const;
    std::vector<std::string> expand_type_names(const std::vector<std::uint32_t> &values) const;

private:
    friend class detail::PolicyParser;

    void finalize();
    static std::uint32_t assign_masks(std::vector<PermissionSymbol> &permissions);

    std::uint32_t version_ = 0U;
    std::uint32_t configuration_flags_ = 0U;
    std::vector<ObjectClass> object_classes_;
    std::vector<CommonPermissionClass> common_permissions_;
    std::vector<TypeSymbol> types_;
    std::vector<TypeAttribute> type_attributes_;
    std::vector<RoleSymbol> roles_;
    std::vector<UserSymbol> users_;
    std::vector<BooleanSymbol> booleans_;
    std::vector<AvRule> avtab_rules_;
    std::vector<Conditional> conditionals_;
    std::vector<FilenameTransition> filename_transitions_;

    std::unordered_map<std::string, std::size_t> class_by_name_;
    std::unordered_map<std::uint32_t, std::size_t> class_by_id_;
    std::unordered_map<std::string, std::size_t> common_by_name_;
    std::unordered_map<std::string, std::size_t> type_by_name_;
    std::unordered_map<std::uint32_t, std::size_t> type_by_id_;
    std::unordered_map<std::string, std::size_t> attribute_by_name_;
    std::unordered_map<std::uint32_t, std::size_t> attribute_by_id_;
    std::unordered_map<std::string, std::size_t> role_by_name_;
    std::unordered_map<std::uint32_t, std::size_t> role_by_id_;
    std::unordered_map<std::string, std::size_t> user_by_name_;
    std::unordered_map<std::uint32_t, std::size_t> user_by_id_;
    std::unordered_map<std::string, std::size_t> boolean_by_name_;
    std::unordered_map<std::uint32_t, std::size_t> boolean_by_id_;
};

namespace detail {

struct TypeRecord {
    std::string name;
    std::uint32_t value = 0U;
    std::uint32_t primary = 0U;
    std::uint32_t flavor = kTypeFlavorType;
    std::vector<std::uint32_t> members;
};

struct CondToken {
    CondOp op = CondOp::boolean;
    std::uint32_t boolean_id = 0U;
};

class PolicyParser {
public:
    explicit PolicyParser(ByteView payload)
        : reader_(payload)
    {
    }

    Result<Policy> parse()
    {
        if (!parse_header()) {
            return Result<Policy>::failure(reader_.error());
        }
        if (!parse_symbol_tables()) {
            return Result<Policy>::failure(reader_.error());
        }
        if (!parse_avtab()) {
            return Result<Policy>::failure(reader_.error());
        }
        if (!parse_conditionals()) {
            return Result<Policy>::failure(reader_.error());
        }
        if (!parse_filename_transitions()) {
            return Result<Policy>::failure(reader_.error());
        }
        if (reader_.remaining() != 0U) {
            reader_.fail(ErrorCode::trailing_data, "payload has unparsed trailing bytes");
            return Result<Policy>::failure(reader_.error());
        }
        policy_.finalize();
        return Result<Policy>::success(std::move(policy_));
    }

private:
    static constexpr std::uint32_t kMaxSymbols = 1000000U;
    static constexpr std::uint32_t kMaxRules = 1000000U;

    bool parse_header()
    {
        std::uint32_t magic = 0U;
        if (!reader_.read_u32(magic)) {
            return false;
        }
        if (magic != kPolicyMagic) {
            return reader_.fail(ErrorCode::bad_magic, "expected 0xf97cff8c");
        }

        const std::uint8_t *identifier = nullptr;
        if (!reader_.read_raw(8U, identifier)) {
            return false;
        }
        static constexpr char kExpectedIdentifier[8] = {'S', 'E', ' ', 'L', 'i', 'n', 'u', 'x'};
        for (std::size_t i = 0U; i < 8U; ++i) {
            if (identifier[i] != static_cast<std::uint8_t>(kExpectedIdentifier[i])) {
                return reader_.fail(ErrorCode::bad_policy_identifier, "expected \"SE Linux\"");
            }
        }

        if (!reader_.read_u32(policy_.version_)) {
            return false;
        }
        if (policy_.version_ < kPolicyVersionMin || policy_.version_ > kPolicyVersionMax) {
            return reader_.fail(ErrorCode::unsupported_version, "supported versions are 30 through 33");
        }
        if (!reader_.read_u32(policy_.configuration_flags_)) {
            return false;
        }
        if ((policy_.configuration_flags_ & (0xFFFFFFFFU ^ kKnownConfigFlags)) != 0U) {
            return reader_.fail(ErrorCode::invalid_configuration, "unknown configuration flag bit");
        }
        return true;
    }

    bool read_table_header(std::uint32_t &nprim, std::uint32_t &count, std::string_view what)
    {
        if (!reader_.read_u32(nprim) || !reader_.read_u32(count)) {
            return false;
        }
        if (nprim > kMaxSymbols || count > kMaxSymbols) {
            return reader_.fail(ErrorCode::excessive_allocation, std::string(what) + " table is too large");
        }
        if (static_cast<std::size_t>(count) > reader_.remaining() / 8U && count != 0U) {
            return reader_.fail(ErrorCode::truncated_payload, std::string(what) + " table entries are truncated");
        }
        return true;
    }

    bool read_permission_table(std::vector<PermissionSymbol> &permissions, std::string_view what)
    {
        std::uint32_t nprim = 0U;
        std::uint32_t count = 0U;
        if (!read_table_header(nprim, count, what)) {
            return false;
        }
        static_cast<void>(nprim);
        permissions.clear();
        permissions.reserve(static_cast<std::size_t>(count));
        for (std::uint32_t i = 0U; i < count; ++i) {
            PermissionSymbol permission;
            if (!reader_.read_string(permission.name, false, "permission") ||
                !reader_.read_u32(permission.value)) {
                return false;
            }
            permissions.push_back(std::move(permission));
        }
        return true;
    }

    bool read_type_record(TypeRecord &record)
    {
        if (!reader_.read_string(record.name, false, "type") ||
            !reader_.read_u32(record.value) ||
            !reader_.read_u32(record.primary) ||
            !reader_.read_u32(record.flavor)) {
            return false;
        }
        if (record.flavor == kTypeFlavorAttribute) {
            if (!reader_.read_ebitmap(record.members, "type attribute")) {
                return false;
            }
        }
        return true;
    }

    bool parse_symbol_tables()
    {
        if (!parse_object_classes() || !parse_common_permissions() ||
            !parse_types() || !parse_type_attributes() ||
            !parse_roles() || !parse_users() || !parse_booleans() ||
            !skip_level_table() || !skip_category_table()) {
            return false;
        }
        return true;
    }

    bool parse_object_classes()
    {
        std::uint32_t nprim = 0U;
        std::uint32_t count = 0U;
        if (!read_table_header(nprim, count, "object class")) {
            return false;
        }
        static_cast<void>(nprim);
        policy_.object_classes_.reserve(static_cast<std::size_t>(count));
        for (std::uint32_t i = 0U; i < count; ++i) {
            ObjectClass object_class;
            if (!reader_.read_string(object_class.name, false, "object class") ||
                !reader_.read_u32(object_class.value) ||
                !read_permission_table(object_class.permissions, "class permission") ||
                !reader_.read_string(object_class.common_name, true, "common permission name")) {
                return false;
            }
            policy_.object_classes_.push_back(std::move(object_class));
        }
        return true;
    }

    bool parse_common_permissions()
    {
        std::uint32_t nprim = 0U;
        std::uint32_t count = 0U;
        if (!read_table_header(nprim, count, "common permission")) {
            return false;
        }
        static_cast<void>(nprim);
        policy_.common_permissions_.reserve(static_cast<std::size_t>(count));
        for (std::uint32_t i = 0U; i < count; ++i) {
            CommonPermissionClass common;
            if (!reader_.read_string(common.name, false, "common permission class") ||
                !reader_.read_u32(common.value) ||
                !read_permission_table(common.permissions, "common permission")) {
                return false;
            }
            policy_.common_permissions_.push_back(std::move(common));
        }
        return true;
    }

    bool parse_types()
    {
        std::uint32_t nprim = 0U;
        std::uint32_t count = 0U;
        if (!read_table_header(nprim, count, "type")) {
            return false;
        }
        static_cast<void>(nprim);
        policy_.types_.reserve(static_cast<std::size_t>(count));
        for (std::uint32_t i = 0U; i < count; ++i) {
            TypeRecord record;
            if (!read_type_record(record)) {
                return false;
            }
            if (record.flavor == kTypeFlavorAttribute) {
                TypeAttribute attribute;
                attribute.name = std::move(record.name);
                attribute.value = record.value;
                attribute.primary = record.primary;
                attribute.flavor = record.flavor;
                attribute.members = std::move(record.members);
                policy_.type_attributes_.push_back(std::move(attribute));
            } else {
                TypeSymbol type;
                type.name = std::move(record.name);
                type.value = record.value;
                type.primary = record.primary;
                type.flavor = record.flavor;
                policy_.types_.push_back(std::move(type));
            }
        }
        return true;
    }

    bool parse_type_attributes()
    {
        std::uint32_t nprim = 0U;
        std::uint32_t count = 0U;
        if (!read_table_header(nprim, count, "type attribute")) {
            return false;
        }
        static_cast<void>(nprim);
        policy_.type_attributes_.reserve(policy_.type_attributes_.size() + static_cast<std::size_t>(count));
        for (std::uint32_t i = 0U; i < count; ++i) {
            TypeRecord record;
            if (!read_type_record(record)) {
                return false;
            }
            TypeAttribute attribute;
            attribute.name = std::move(record.name);
            attribute.value = record.value;
            attribute.primary = record.primary;
            attribute.flavor = kTypeFlavorAttribute;
            attribute.members = std::move(record.members);
            policy_.type_attributes_.push_back(std::move(attribute));
        }
        return true;
    }

    bool parse_roles()
    {
        std::uint32_t nprim = 0U;
        std::uint32_t count = 0U;
        if (!read_table_header(nprim, count, "role")) {
            return false;
        }
        static_cast<void>(nprim);
        policy_.roles_.reserve(static_cast<std::size_t>(count));
        for (std::uint32_t i = 0U; i < count; ++i) {
            RoleSymbol role;
            if (!reader_.read_string(role.name, false, "role") ||
                !reader_.read_u32(role.value) ||
                !reader_.read_ebitmap(role.dominates, "role dominate") ||
                !reader_.read_ebitmap(role.types, "role type")) {
                return false;
            }
            policy_.roles_.push_back(std::move(role));
        }
        return true;
    }

    bool parse_users()
    {
        std::uint32_t nprim = 0U;
        std::uint32_t count = 0U;
        if (!read_table_header(nprim, count, "user")) {
            return false;
        }
        static_cast<void>(nprim);
        policy_.users_.reserve(static_cast<std::size_t>(count));
        for (std::uint32_t i = 0U; i < count; ++i) {
            UserSymbol user;
            if (!reader_.read_string(user.name, false, "user") ||
                !reader_.read_u32(user.value) ||
                !reader_.read_ebitmap(user.roles, "user role")) {
                return false;
            }
            policy_.users_.push_back(std::move(user));
        }
        return true;
    }

    bool parse_booleans()
    {
        std::uint32_t nprim = 0U;
        std::uint32_t count = 0U;
        if (!read_table_header(nprim, count, "boolean")) {
            return false;
        }
        static_cast<void>(nprim);
        policy_.booleans_.reserve(static_cast<std::size_t>(count));
        for (std::uint32_t i = 0U; i < count; ++i) {
            BooleanSymbol boolean_symbol;
            std::uint32_t state = 0U;
            if (!reader_.read_string(boolean_symbol.name, false, "boolean") ||
                !reader_.read_u32(boolean_symbol.value) ||
                !reader_.read_u32(state)) {
                return false;
            }
            if (state > 1U) {
                return reader_.fail(ErrorCode::malformed_payload, "boolean state is not 0 or 1");
            }
            boolean_symbol.state = state != 0U;
            policy_.booleans_.push_back(std::move(boolean_symbol));
        }
        return true;
    }

    bool skip_level_table()
    {
        std::uint32_t nprim = 0U;
        std::uint32_t count = 0U;
        if (!read_table_header(nprim, count, "level")) {
            return false;
        }
        if (count != 0U || nprim != 0U) {
            return reader_.fail(ErrorCode::malformed_payload, "MLS level table is not supported by this core parser");
        }
        return true;
    }

    bool skip_category_table()
    {
        std::uint32_t nprim = 0U;
        std::uint32_t count = 0U;
        if (!read_table_header(nprim, count, "category")) {
            return false;
        }
        if (count != 0U || nprim != 0U) {
            return reader_.fail(ErrorCode::malformed_payload, "MLS category table is not supported by this core parser");
        }
        return true;
    }

    bool read_avtab_rule(AvRule &rule)
    {
        rule.offset = reader_.position();
        if (!reader_.read_u16(rule.source_type) ||
            !reader_.read_u16(rule.target_type) ||
            !reader_.read_u16(rule.target_class) ||
            !reader_.read_u16(rule.specified)) {
            return false;
        }
        if ((rule.specified & static_cast<std::uint16_t>(0xFFFFU ^ kKnownAvtabFlags)) != 0U) {
            return reader_.fail(ErrorCode::malformed_payload, "AVTAB rule has unknown specified flags");
        }
        const std::uint16_t xperm_flags = static_cast<std::uint16_t>(
            kAvtabXpermsAllowed | kAvtabXpermsAuditAllow | kAvtabXpermsDontAudit);
        if ((rule.specified & xperm_flags) != 0U) {
            if (!reader_.read_u8(rule.extended_specified) ||
                !reader_.read_u8(rule.extended_driver)) {
                return false;
            }
            for (std::size_t word = 0U; word < 8U; ++word) {
                std::uint32_t bits = 0U;
                if (!reader_.read_u32(bits)) {
                    return false;
                }
                const std::size_t target = word / 2U;
                const std::uint32_t shift = static_cast<std::uint32_t>((word % 2U) * 32U);
                rule.extended_permissions[target] |= static_cast<std::uint64_t>(bits) << shift;
            }
            rule.has_extended_permissions = true;
            return true;
        }

        std::uint32_t value = 0U;
        if (!reader_.read_u32(value)) {
            return false;
        }
        const std::uint16_t type_flags = static_cast<std::uint16_t>(
            kAvtabTransition | kAvtabChange | kAvtabMember | kAvtabType);
        const std::uint16_t av_flags = static_cast<std::uint16_t>(
            kAvtabAllowed | kAvtabAuditAllow | kAvtabAuditDeny);
        if ((rule.specified & kAvtabType) != 0U ||
            ((rule.specified & type_flags) != 0U && (rule.specified & av_flags) == 0U)) {
            rule.has_transition_type = true;
            rule.transition_type = value;
        } else {
            rule.permissions = value;
        }
        return true;
    }

    bool read_rule_list(std::vector<AvRule> &rules, std::uint32_t count, bool conditional,
                        bool branch, std::size_t conditional_index)
    {
        if (count > kMaxRules) {
            return reader_.fail(ErrorCode::excessive_allocation, "conditional rule list is too large");
        }
        if (static_cast<std::size_t>(count) > reader_.remaining() / 12U && count != 0U) {
            return reader_.fail(ErrorCode::truncated_payload, "conditional rule list is truncated");
        }
        rules.reserve(static_cast<std::size_t>(count));
        for (std::uint32_t i = 0U; i < count; ++i) {
            AvRule rule;
            if (!read_avtab_rule(rule)) {
                return false;
            }
            rule.conditional = conditional;
            rule.condition_branch = branch;
            rule.conditional_index = conditional_index;
            rules.push_back(rule);
        }
        return true;
    }

    bool parse_avtab()
    {
        std::uint32_t count = 0U;
        if (!reader_.read_u32(count)) {
            return false;
        }
        if (count > kMaxRules) {
            return reader_.fail(ErrorCode::excessive_allocation, "AVTAB is too large");
        }
        if (static_cast<std::size_t>(count) > reader_.remaining() / 12U && count != 0U) {
            return reader_.fail(ErrorCode::truncated_payload, "AVTAB entries are truncated");
        }
        policy_.avtab_rules_.reserve(static_cast<std::size_t>(count));
        for (std::uint32_t i = 0U; i < count; ++i) {
            AvRule rule;
            if (!read_avtab_rule(rule)) {
                return false;
            }
            policy_.avtab_rules_.push_back(std::move(rule));
        }
        return true;
    }

    bool parse_expression(CondExpr &expression)
    {
        std::uint32_t token_count = 0U;
        if (!reader_.read_u32(token_count)) {
            return false;
        }
        if (token_count == 0U || token_count > 4096U) {
            return reader_.fail(ErrorCode::malformed_payload, "conditional expression token count is invalid");
        }
        if (static_cast<std::size_t>(token_count) > reader_.remaining() / 4U) {
            return reader_.fail(ErrorCode::truncated_payload, "conditional expression is truncated");
        }
        std::vector<CondToken> tokens;
        tokens.reserve(static_cast<std::size_t>(token_count));
        for (std::uint32_t i = 0U; i < token_count; ++i) {
            std::uint32_t raw_op = 0U;
            std::uint32_t operand = 0U;
            if (!reader_.read_u32(raw_op) || !reader_.read_u32(operand)) {
                return false;
            }
            CondToken token;
            if (raw_op < static_cast<std::uint32_t>(CondOp::boolean) ||
                raw_op > static_cast<std::uint32_t>(CondOp::logical_or)) {
                return reader_.fail(ErrorCode::malformed_payload, "conditional expression operator is unknown");
            }
            token.op = static_cast<CondOp>(raw_op);
            if (token.op == CondOp::boolean) {
                token.boolean_id = operand;
            }
            tokens.push_back(token);
        }
        std::size_t cursor = 0U;
        if (!parse_expression_node(tokens, cursor, expression)) {
            return false;
        }
        if (cursor != tokens.size()) {
            return reader_.fail(ErrorCode::malformed_payload, "conditional expression has unused tokens");
        }
        return true;
    }

    bool parse_expression_node(const std::vector<CondToken> &tokens, std::size_t &cursor,
                               CondExpr &expression)
    {
        if (cursor >= tokens.size()) {
            return reader_.fail(ErrorCode::malformed_payload, "conditional expression is incomplete");
        }
        const CondToken token = tokens[cursor];
        ++cursor;
        expression.op = token.op;
        expression.boolean_id = token.boolean_id;
        expression.operands.clear();

        std::size_t operand_count = 0U;
        if (token.op == CondOp::logical_not) {
            operand_count = 1U;
        } else if (token.op == CondOp::logical_and || token.op == CondOp::logical_or) {
            operand_count = 2U;
        }
        expression.operands.reserve(operand_count);
        for (std::size_t i = 0U; i < operand_count; ++i) {
            CondExpr operand;
            if (!parse_expression_node(tokens, cursor, operand)) {
                return false;
            }
            expression.operands.push_back(std::move(operand));
        }
        return true;
    }

    bool parse_conditionals()
    {
        std::uint32_t count = 0U;
        if (!reader_.read_u32(count)) {
            return false;
        }
        if (count > kMaxRules) {
            return reader_.fail(ErrorCode::excessive_allocation, "conditional list is too large");
        }
        if (static_cast<std::size_t>(count) > reader_.remaining() / 12U && count != 0U) {
            return reader_.fail(ErrorCode::truncated_payload, "conditional list is truncated");
        }
        policy_.conditionals_.reserve(static_cast<std::size_t>(count));
        for (std::uint32_t i = 0U; i < count; ++i) {
            Conditional conditional;
            if (!reader_.read_u32(conditional.current_state) ||
                !parse_expression(conditional.expression)) {
                return false;
            }
            std::uint32_t true_count = 0U;
            if (!reader_.read_u32(true_count) ||
                !read_rule_list(conditional.true_rules, true_count, true, true,
                                static_cast<std::size_t>(i))) {
                return false;
            }
            std::uint32_t false_count = 0U;
            if (!reader_.read_u32(false_count) ||
                !read_rule_list(conditional.false_rules, false_count, true, false,
                                static_cast<std::size_t>(i))) {
                return false;
            }
            policy_.conditionals_.push_back(std::move(conditional));
        }
        return true;
    }

    bool parse_filename_transitions()
    {
        std::uint32_t count = 0U;
        if (!reader_.read_u32(count)) {
            return false;
        }
        if (count > kMaxRules) {
            return reader_.fail(ErrorCode::excessive_allocation, "filename transition table is too large");
        }
        if (static_cast<std::size_t>(count) > reader_.remaining() / 16U && count != 0U) {
            return reader_.fail(ErrorCode::truncated_payload, "filename transition table is truncated");
        }
        policy_.filename_transitions_.reserve(static_cast<std::size_t>(count));
        for (std::uint32_t i = 0U; i < count; ++i) {
            FilenameTransition transition;
            if (!reader_.read_u32(transition.source_type) ||
                !reader_.read_u32(transition.target_type) ||
                !reader_.read_u32(transition.target_class) ||
                !reader_.read_u32(transition.result_type) ||
                !reader_.read_string(transition.name, false, "filename transition")) {
                return false;
            }
            policy_.filename_transitions_.push_back(std::move(transition));
        }
        return true;
    }

    detail::BinaryReader reader_;
    Policy policy_;
};

} // namespace detail

inline Result<Policy> Policy::parse(ByteView payload)
{
    detail::PolicyParser parser(payload);
    return parser.parse();
}

inline std::uint32_t Policy::assign_masks(std::vector<PermissionSymbol> &permissions)
{
    bool zero_based = false;
    for (const PermissionSymbol &permission : permissions) {
        if (permission.value == 0U) {
            zero_based = true;
            break;
        }
    }
    std::uint32_t all = 0U;
    for (PermissionSymbol &permission : permissions) {
        std::uint32_t bit = 0U;
        if (zero_based) {
            bit = permission.value;
        } else if (permission.value > 0U && permission.value <= 32U) {
            bit = permission.value - 1U;
        } else {
            bit = 32U;
        }
        if (bit < 32U) {
            permission.mask = 1U << bit;
            all |= permission.mask;
        } else {
            permission.mask = 0U;
        }
    }
    return all;
}

inline void Policy::finalize()
{
    for (std::size_t i = 0U; i < object_classes_.size(); ++i) {
        ObjectClass &object_class = object_classes_[i];
        assign_masks(object_class.permissions);
        class_by_name_.emplace(object_class.name, i);
        class_by_id_.emplace(object_class.value, i);
    }
    for (std::size_t i = 0U; i < common_permissions_.size(); ++i) {
        CommonPermissionClass &common = common_permissions_[i];
        assign_masks(common.permissions);
        common_by_name_.emplace(common.name, i);
    }
    for (std::size_t i = 0U; i < types_.size(); ++i) {
        type_by_name_.emplace(types_[i].name, i);
        type_by_id_.emplace(types_[i].value, i);
    }
    for (std::size_t i = 0U; i < type_attributes_.size(); ++i) {
        attribute_by_name_.emplace(type_attributes_[i].name, i);
        attribute_by_id_.emplace(type_attributes_[i].value, i);
    }
    for (std::size_t i = 0U; i < roles_.size(); ++i) {
        role_by_name_.emplace(roles_[i].name, i);
        role_by_id_.emplace(roles_[i].value, i);
    }
    for (std::size_t i = 0U; i < users_.size(); ++i) {
        user_by_name_.emplace(users_[i].name, i);
        user_by_id_.emplace(users_[i].value, i);
    }
    for (std::size_t i = 0U; i < booleans_.size(); ++i) {
        boolean_by_name_.emplace(booleans_[i].name, i);
        boolean_by_id_.emplace(booleans_[i].value, i);
    }
}

inline const ObjectClass *Policy::find_object_class(std::string_view name) const noexcept
{
    const auto it = class_by_name_.find(std::string(name));
    if (it == class_by_name_.end()) {
        return nullptr;
    }
    return &object_classes_[it->second];
}

inline const ObjectClass *Policy::find_object_class(std::uint32_t value) const noexcept
{
    const auto it = class_by_id_.find(value);
    if (it == class_by_id_.end()) {
        return nullptr;
    }
    return &object_classes_[it->second];
}

inline const CommonPermissionClass *Policy::find_common_permission(std::string_view name) const noexcept
{
    const auto it = common_by_name_.find(std::string(name));
    if (it == common_by_name_.end()) {
        return nullptr;
    }
    return &common_permissions_[it->second];
}

inline const TypeSymbol *Policy::find_type(std::string_view name) const noexcept
{
    const auto it = type_by_name_.find(std::string(name));
    if (it == type_by_name_.end()) {
        return nullptr;
    }
    return &types_[it->second];
}

inline const TypeSymbol *Policy::find_type(std::uint32_t value) const noexcept
{
    const auto it = type_by_id_.find(value);
    if (it == type_by_id_.end()) {
        return nullptr;
    }
    return &types_[it->second];
}

inline const TypeAttribute *Policy::find_type_attribute(std::string_view name) const noexcept
{
    const auto it = attribute_by_name_.find(std::string(name));
    if (it == attribute_by_name_.end()) {
        return nullptr;
    }
    return &type_attributes_[it->second];
}

inline const TypeAttribute *Policy::find_type_attribute(std::uint32_t value) const noexcept
{
    const auto it = attribute_by_id_.find(value);
    if (it == attribute_by_id_.end()) {
        return nullptr;
    }
    return &type_attributes_[it->second];
}

inline const RoleSymbol *Policy::find_role(std::string_view name) const noexcept
{
    const auto it = role_by_name_.find(std::string(name));
    if (it == role_by_name_.end()) {
        return nullptr;
    }
    return &roles_[it->second];
}

inline const RoleSymbol *Policy::find_role(std::uint32_t value) const noexcept
{
    const auto it = role_by_id_.find(value);
    if (it == role_by_id_.end()) {
        return nullptr;
    }
    return &roles_[it->second];
}

inline const UserSymbol *Policy::find_user(std::string_view name) const noexcept
{
    const auto it = user_by_name_.find(std::string(name));
    if (it == user_by_name_.end()) {
        return nullptr;
    }
    return &users_[it->second];
}

inline const UserSymbol *Policy::find_user(std::uint32_t value) const noexcept
{
    const auto it = user_by_id_.find(value);
    if (it == user_by_id_.end()) {
        return nullptr;
    }
    return &users_[it->second];
}

inline const BooleanSymbol *Policy::find_boolean(std::string_view name) const noexcept
{
    const auto it = boolean_by_name_.find(std::string(name));
    if (it == boolean_by_name_.end()) {
        return nullptr;
    }
    return &booleans_[it->second];
}

inline const BooleanSymbol *Policy::find_boolean(std::uint32_t value) const noexcept
{
    const auto it = boolean_by_id_.find(value);
    if (it == boolean_by_id_.end()) {
        return nullptr;
    }
    return &booleans_[it->second];
}

inline std::string Policy::class_name(std::uint32_t value) const
{
    const ObjectClass *object_class = find_object_class(value);
    return object_class == nullptr ? std::string() : object_class->name;
}

inline std::uint32_t Policy::permission_mask(const ObjectClass &object_class,
                                             std::string_view permission) const noexcept
{
    for (const PermissionSymbol &symbol : object_class.permissions) {
        if (symbol.name == permission) {
            return symbol.mask;
        }
    }
    if (!object_class.common_name.empty()) {
        const CommonPermissionClass *common = find_common_permission(object_class.common_name);
        if (common != nullptr) {
            for (const PermissionSymbol &symbol : common->permissions) {
                if (symbol.name == permission) {
                    return symbol.mask;
                }
            }
        }
    }
    return 0U;
}

inline std::uint32_t Policy::all_permission_mask(const ObjectClass &object_class) const noexcept
{
    std::uint32_t mask = 0U;
    for (const PermissionSymbol &symbol : object_class.permissions) {
        mask |= symbol.mask;
    }
    if (!object_class.common_name.empty()) {
        const CommonPermissionClass *common = find_common_permission(object_class.common_name);
        if (common != nullptr) {
            for (const PermissionSymbol &symbol : common->permissions) {
                mask |= symbol.mask;
            }
        }
    }
    return mask;
}

inline std::vector<std::string> Policy::permission_names(const ObjectClass &object_class,
                                                         std::uint32_t mask) const
{
    std::vector<std::string> names;
    for (const PermissionSymbol &symbol : object_class.permissions) {
        if ((mask & symbol.mask) != 0U) {
            names.push_back(symbol.name);
        }
    }
    if (!object_class.common_name.empty()) {
        const CommonPermissionClass *common = find_common_permission(object_class.common_name);
        if (common != nullptr) {
            for (const PermissionSymbol &symbol : common->permissions) {
                if ((mask & symbol.mask) != 0U) {
                    names.push_back(symbol.name);
                }
            }
        }
    }
    return names;
}

inline std::string Policy::permission_name(const ObjectClass &object_class, std::uint32_t mask) const
{
    const std::vector<std::string> names = permission_names(object_class, mask);
    if (names.empty()) {
        return std::string();
    }
    std::string text;
    for (std::size_t i = 0U; i < names.size(); ++i) {
        if (i != 0U) {
            text += ",";
        }
        text += names[i];
    }
    return text;
}

inline std::string Policy::type_name(std::uint32_t value) const
{
    const TypeSymbol *type = find_type(value);
    if (type != nullptr) {
        return type->name;
    }
    const TypeAttribute *attribute = find_type_attribute(value);
    return attribute == nullptr ? std::string() : attribute->name;
}

inline bool Policy::is_attribute(std::uint32_t value) const noexcept
{
    return attribute_by_id_.find(value) != attribute_by_id_.end();
}

inline bool Policy::is_attribute(std::string_view name) const noexcept
{
    return attribute_by_name_.find(std::string(name)) != attribute_by_name_.end();
}

inline std::vector<std::uint32_t> Policy::expand_type(std::uint32_t value) const
{
    std::vector<std::uint32_t> result;
    std::unordered_set<std::uint32_t> visiting;

    const auto expand_impl = [&](const auto &self, std::uint32_t current) -> void {
        if (current == 0U || visiting.find(current) != visiting.end()) {
            return;
        }
        const TypeSymbol *type = find_type(current);
        if (type != nullptr) {
            if (type->flavor == kTypeFlavorAlias && type->primary != 0U && type->primary != current) {
                self(self, type->primary);
                return;
            }
            result.push_back(current);
            return;
        }
        const TypeAttribute *attribute = find_type_attribute(current);
        if (attribute == nullptr) {
            return;
        }
        visiting.insert(current);
        for (std::uint32_t member : attribute->members) {
            self(self, member);
        }
        visiting.erase(current);
    };

    expand_impl(expand_impl, value);
    return result;
}

inline std::vector<std::uint32_t> Policy::expand_type_name(std::string_view name) const
{
    const TypeSymbol *type = find_type(name);
    if (type != nullptr) {
        return expand_type(type->value);
    }
    const TypeAttribute *attribute = find_type_attribute(name);
    if (attribute != nullptr) {
        return expand_type(attribute->value);
    }
    return {};
}

inline std::vector<std::string> Policy::expand_type_names(std::uint32_t value) const
{
    std::vector<std::string> names;
    for (std::uint32_t member : expand_type(value)) {
        names.push_back(type_name(member));
    }
    return names;
}

inline std::vector<std::string> Policy::expand_type_names(
    const std::vector<std::uint32_t> &values) const
{
    std::vector<std::string> names;
    for (std::uint32_t value : values) {
        const std::vector<std::string> expanded = expand_type_names(value);
        names.insert(names.end(), expanded.begin(), expanded.end());
    }
    return names;
}

} // namespace selinux_guard

#endif // SELINUX_GUARD_POLICY_HPP
