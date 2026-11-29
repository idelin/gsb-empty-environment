#include "btf_audit.h"

#include <cstdint>
#include <cstring>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

namespace {

constexpr std::uint8_t kInt = 1U;
constexpr std::uint8_t kPtr = 2U;
constexpr std::uint8_t kArray = 3U;
constexpr std::uint8_t kStruct = 4U;
constexpr std::uint8_t kUnion = 5U;
constexpr std::uint8_t kEnum = 6U;
constexpr std::uint8_t kFwd = 7U;
constexpr std::uint8_t kTypedef = 8U;
constexpr std::uint8_t kVolatile = 9U;
constexpr std::uint8_t kConst = 10U;
constexpr std::uint8_t kRestrict = 11U;
constexpr std::uint8_t kFunc = 12U;
constexpr std::uint8_t kFuncProto = 13U;
constexpr std::uint8_t kVar = 14U;
constexpr std::uint8_t kDatasec = 15U;
constexpr std::uint8_t kFloat = 16U;
constexpr std::uint8_t kDeclTag = 17U;
constexpr std::uint8_t kTypeTag = 18U;
constexpr std::uint8_t kEnum64 = 19U;

struct Member {
    std::uint32_t name_off = 0;
    std::uint32_t type = 0;
    std::uint32_t bit_offset = 0;
    std::uint32_t bitfield_size = 0;
};

struct EnumValue {
    std::uint32_t name_off = 0;
    std::int32_t value = 0;
};

struct Enum64Value {
    std::uint32_t name_off = 0;
    std::uint64_t value = 0;
};

struct Param {
    std::uint32_t name_off = 0;
    std::uint32_t type = 0;
};

struct SecInfo {
    std::uint32_t type = 0;
    std::uint32_t offset = 0;
    std::uint32_t size = 0;
};

void put_u16(std::vector<std::uint8_t>& output, std::uint16_t value)
{
    output.push_back(static_cast<std::uint8_t>(value & 0xFFU));
    output.push_back(static_cast<std::uint8_t>((value >> 8U) & 0xFFU));
}

void put_u32(std::vector<std::uint8_t>& output, std::uint32_t value)
{
    output.push_back(static_cast<std::uint8_t>(value & 0xFFU));
    output.push_back(static_cast<std::uint8_t>((value >> 8U) & 0xFFU));
    output.push_back(static_cast<std::uint8_t>((value >> 16U) & 0xFFU));
    output.push_back(static_cast<std::uint8_t>((value >> 24U) & 0xFFU));
}

std::uint32_t get_u32(const std::vector<std::uint8_t>& image,
                      std::size_t offset)
{
    return static_cast<std::uint32_t>(image[offset]) |
           (static_cast<std::uint32_t>(image[offset + 1U]) << 8U) |
           (static_cast<std::uint32_t>(image[offset + 2U]) << 16U) |
           (static_cast<std::uint32_t>(image[offset + 3U]) << 24U);
}

void set_u32(std::vector<std::uint8_t>& image, std::size_t offset,
             std::uint32_t value)
{
    image[offset] = static_cast<std::uint8_t>(value & 0xFFU);
    image[offset + 1U] =
        static_cast<std::uint8_t>((value >> 8U) & 0xFFU);
    image[offset + 2U] =
        static_cast<std::uint8_t>((value >> 16U) & 0xFFU);
    image[offset + 3U] =
        static_cast<std::uint8_t>((value >> 24U) & 0xFFU);
}

class BtfBuilder {
public:
    BtfBuilder() { strings_.push_back(0U); }

    std::uint32_t add_string(const char* text)
    {
        const std::uint32_t offset =
            static_cast<std::uint32_t>(strings_.size());
        for (const char* cursor = text; *cursor != '\0'; ++cursor) {
            strings_.push_back(static_cast<std::uint8_t>(*cursor));
        }
        strings_.push_back(0U);
        return offset;
    }

    std::uint32_t next_id() const
    {
        return static_cast<std::uint32_t>(type_count_ + 1U);
    }

    std::uint32_t add_int(const char* name, std::uint32_t size,
                          std::uint32_t nr_bits,
                          std::uint32_t bits_offset,
                          std::uint32_t encoding)
    {
        const std::uint32_t id =
            append_type(add_string(name), kInt, 0U, false, size);
        put_u32(types_, (encoding << 24U) | (bits_offset << 16U) | nr_bits);
        return id;
    }

    std::uint32_t add_ptr(const char* name, std::uint32_t target)
    {
        return append_type(add_string(name), kPtr, 0U, false, target);
    }

    std::uint32_t add_array(const char* name, std::uint32_t element_type,
                            std::uint32_t index_type,
                            std::uint32_t element_count)
    {
        const std::uint32_t id =
            append_type(add_string(name), kArray, 0U, false, 0U);
        put_u32(types_, element_type);
        put_u32(types_, index_type);
        put_u32(types_, element_count);
        return id;
    }

    std::uint32_t add_struct(const char* name, std::uint32_t size,
                             const std::vector<Member>& members,
                             bool kflag = false)
    {
        return add_aggregate(name, kStruct, size, members, kflag);
    }

    std::uint32_t add_union(const char* name, std::uint32_t size,
                            const std::vector<Member>& members,
                            bool kflag = false)
    {
        return add_aggregate(name, kUnion, size, members, kflag);
    }

    std::uint32_t add_enum(const char* name, std::uint32_t size,
                           const std::vector<EnumValue>& values,
                           bool kflag = false)
    {
        const std::uint32_t id = append_type(
            add_string(name), kEnum, static_cast<std::uint32_t>(values.size()),
            kflag, size);
        for (const EnumValue& value : values) {
            put_u32(types_, value.name_off);
            put_u32(types_, static_cast<std::uint32_t>(value.value));
        }
        return id;
    }

    std::uint32_t add_fwd(const char* name)
    {
        return append_type(add_string(name), kFwd, 0U, false, 0U);
    }

    std::uint32_t add_typedef(const char* name, std::uint32_t target)
    {
        return append_type(add_string(name), kTypedef, 0U, false, target);
    }

    std::uint32_t add_qualifier(std::uint8_t kind, const char* name,
                                std::uint32_t target)
    {
        return append_type(add_string(name), kind, 0U, false, target);
    }

    std::uint32_t add_func_proto(const char* name, std::uint32_t return_type,
                                 const std::vector<Param>& parameters)
    {
        const std::uint32_t id = append_type(
            add_string(name), kFuncProto,
            static_cast<std::uint32_t>(parameters.size()), false,
            return_type);
        for (const Param& parameter : parameters) {
            put_u32(types_, parameter.name_off);
            put_u32(types_, parameter.type);
        }
        return id;
    }

    std::uint32_t add_func(const char* name, std::uint32_t proto_type,
                           std::uint32_t linkage)
    {
        return append_type(add_string(name), kFunc, linkage, false,
                           proto_type);
    }

    std::uint32_t add_var(const char* name, std::uint32_t type,
                          std::uint32_t linkage)
    {
        return append_type(add_string(name), kVar, linkage, false, type);
    }

    std::uint32_t add_datasec(const char* name, std::uint32_t size,
                              const std::vector<SecInfo>& variables)
    {
        const std::uint32_t id = append_type(
            add_string(name), kDatasec,
            static_cast<std::uint32_t>(variables.size()), false, size);
        for (const SecInfo& variable : variables) {
            put_u32(types_, variable.type);
            put_u32(types_, variable.offset);
            put_u32(types_, variable.size);
        }
        return id;
    }

    std::uint32_t add_float(const char* name, std::uint32_t size)
    {
        return append_type(add_string(name), kFloat, 0U, false, size);
    }

    std::uint32_t add_decl_tag(const char* name, std::uint32_t target,
                               std::int32_t component_index)
    {
        const std::uint32_t id =
            append_type(add_string(name), kDeclTag, 0U, false, target);
        put_u32(types_, static_cast<std::uint32_t>(component_index));
        return id;
    }

    std::uint32_t add_type_tag(const char* name, std::uint32_t target)
    {
        return append_type(add_string(name), kTypeTag, 0U, false, target);
    }

    std::uint32_t add_enum64(const char* name, std::uint32_t size,
                             const std::vector<Enum64Value>& values,
                             bool kflag = false)
    {
        const std::uint32_t id = append_type(
            add_string(name), kEnum64,
            static_cast<std::uint32_t>(values.size()), kflag, size);
        for (const Enum64Value& value : values) {
            put_u32(types_, value.name_off);
            put_u32(types_, static_cast<std::uint32_t>(value.value));
            put_u32(types_,
                    static_cast<std::uint32_t>(value.value >> 32U));
        }
        return id;
    }

    std::vector<std::uint8_t> finish() const
    {
        const std::uint32_t type_length =
            static_cast<std::uint32_t>(types_.size());
        const std::uint32_t string_length =
            static_cast<std::uint32_t>(strings_.size());

        std::vector<std::uint8_t> image;
        image.reserve(24U + types_.size() + strings_.size());
        put_u16(image, 0xEB9FU);
        image.push_back(1U);
        image.push_back(0U);
        put_u32(image, 24U);
        put_u32(image, 0U);
        put_u32(image, type_length);
        put_u32(image, type_length);
        put_u32(image, string_length);
        image.insert(image.end(), types_.begin(), types_.end());
        image.insert(image.end(), strings_.begin(), strings_.end());
        return image;
    }

private:
    std::uint32_t append_type(std::uint32_t name_off, std::uint8_t kind,
                              std::uint32_t vlen, bool kflag,
                              std::uint32_t size_or_type)
    {
        const std::uint32_t id =
            static_cast<std::uint32_t>(type_count_ + 1U);
        std::uint32_t info = (static_cast<std::uint32_t>(kind) << 24U) |
                             (vlen & 0xFFFFU);
        if (kflag) {
            info |= 0x80000000U;
        }
        put_u32(types_, name_off);
        put_u32(types_, info);
        put_u32(types_, size_or_type);
        ++type_count_;
        return id;
    }

    std::uint32_t add_aggregate(const char* name, std::uint8_t kind,
                                std::uint32_t size,
                                const std::vector<Member>& members,
                                bool kflag)
    {
        const std::uint32_t id = append_type(
            add_string(name), kind, static_cast<std::uint32_t>(members.size()),
            kflag, size);
        for (const Member& member : members) {
            std::uint32_t encoded = member.bit_offset;
            if (kflag) {
                encoded |= (member.bitfield_size & 0xFFU) << 24U;
            }
            put_u32(types_, member.name_off);
            put_u32(types_, member.type);
            put_u32(types_, encoded);
        }
        return id;
    }

    std::vector<std::uint8_t> types_;
    std::vector<std::uint8_t> strings_;
    std::size_t type_count_ = 0U;
};

int checks = 0;
int failures = 0;

void check(bool condition, const std::string& name)
{
    ++checks;
    if (!condition) {
        ++failures;
        std::cerr << "FAIL: " << name << '\n';
    }
}

void expect_ok(const std::string& name,
               const std::vector<std::uint8_t>& image,
               std::size_t expected_types)
{
    const btf_audit::AuditResult result = btf_audit::audit(image);
    if (!result.ok()) {
        std::cerr << "FAIL: " << name << " returned "
                  << btf_audit::status_name(result.status) << " at "
                  << result.error_offset << ": " << result.message << '\n';
    }
    check(result.ok(), name);
    check(result.type_count == expected_types, name + " type count");
}

void expect_status(const std::string& name,
                   const std::vector<std::uint8_t>& image,
                   btf_audit::Status expected)
{
    const btf_audit::AuditResult result = btf_audit::audit(image);
    if (result.status != expected) {
        std::cerr << "FAIL: " << name << " expected "
                  << btf_audit::status_name(expected) << ", got "
                  << btf_audit::status_name(result.status) << ": "
                  << result.message << '\n';
    }
    check(result.status == expected, name);
}

std::vector<std::uint8_t> make_single_int()
{
    BtfBuilder builder;
    const std::uint32_t id =
        builder.add_int("int", 4U, 32U, 0U, 1U);
    check(id == 1U, "single int id");
    return builder.finish();
}

std::vector<std::uint8_t> make_valid_complex()
{
    BtfBuilder builder;

    const std::uint32_t int_id =
        builder.add_int("int", 4U, 32U, 0U, 1U);
    const std::uint32_t u32_id =
        builder.add_int("u32", 4U, 32U, 0U, 0U);
    const std::uint32_t node_ptr_id = builder.add_ptr("node_ptr", 7U);
    const std::uint32_t array_id =
        builder.add_array("u32x4", u32_id, u32_id, 4U);
    const std::uint32_t pair_id = builder.add_struct(
        "pair", 8U,
        {
            Member{builder.add_string("a"), u32_id, 0U, 0U},
            Member{builder.add_string("b"), u32_id, 32U, 0U},
        });
    const std::uint32_t union_id = builder.add_union(
        "value_union", 48U,
        {
            Member{builder.add_string("as_pair"), pair_id, 0U, 0U},
            Member{builder.add_string("as_node"), 7U, 0U, 0U},
        },
        true);
    const std::uint32_t node_id = builder.add_struct(
        "node", 32U,
        {
            Member{builder.add_string("value"), u32_id, 0U, 0U},
            Member{builder.add_string("flags"), u32_id, 32U, 3U},
            Member{builder.add_string("next"), node_ptr_id, 64U, 0U},
            Member{builder.add_string("data"), array_id, 128U, 0U},
        },
        true);
    const std::uint32_t node_t_id =
        builder.add_typedef("node_t", node_id);
    const std::uint32_t outer_id = builder.add_struct(
        "outer", 48U,
        {
            Member{builder.add_string("pair"), pair_id, 0U, 0U},
            Member{builder.add_string("kind"), u32_id, 64U, 5U},
            Member{builder.add_string("node"), node_id, 128U, 0U},
        },
        true);
    const std::uint32_t proto_id = builder.add_func_proto(
        "fn_t", int_id,
        {
            Param{builder.add_string("n"), node_ptr_id},
            Param{builder.add_string("v"), int_id},
        });
    const std::uint32_t func_id =
        builder.add_func("fn", proto_id, 1U);
    const std::uint32_t var_node_id =
        builder.add_var("v1", node_t_id, 1U);
    const std::uint32_t var_u32_id =
        builder.add_var("v2", u32_id, 1U);
    const std::uint32_t datasec_id = builder.add_datasec(
        "layout", 40U,
        {
            SecInfo{var_node_id, 0U, 32U},
            SecInfo{var_u32_id, 32U, 4U},
        });
    const std::uint32_t enum_id = builder.add_enum(
        "colors", 4U,
        {
            EnumValue{builder.add_string("E0"), 0},
            EnumValue{builder.add_string("E1"), -1},
        },
        true);
    const std::uint32_t fwd_id = builder.add_fwd("fwd");
    const std::uint32_t decl_tag_id = builder.add_decl_tag(
        "some_tag", node_t_id, -1);
    const std::uint32_t type_tag_id =
        builder.add_type_tag("tag", node_t_id);
    const std::uint32_t float_id = builder.add_float("double", 8U);
    const std::uint32_t enum64_id = builder.add_enum64(
        "wide", 8U,
        {
            Enum64Value{builder.add_string("E64"), 0xFFFFFFFFFFFFFFFFULL},
        },
        true);
    const std::uint32_t const_id =
        builder.add_qualifier(kConst, "const_u32", u32_id);
    const std::uint32_t volatile_id =
        builder.add_qualifier(kVolatile, "volatile_u32", u32_id);
    const std::uint32_t restrict_id =
        builder.add_qualifier(kRestrict, "restrict_node_ptr", node_ptr_id);

    check(int_id == 1U, "complex int id");
    check(u32_id == 2U, "complex u32 id");
    check(node_ptr_id == 3U, "complex ptr id");
    check(array_id == 4U, "complex array id");
    check(pair_id == 5U, "complex pair id");
    check(union_id == 6U, "complex union id");
    check(node_id == 7U, "complex node id");
    check(node_t_id == 8U, "complex typedef id");
    check(outer_id == 9U, "complex outer id");
    check(proto_id == 10U, "complex proto id");
    check(func_id == 11U, "complex func id");
    check(var_node_id == 12U, "complex var node id");
    check(var_u32_id == 13U, "complex var u32 id");
    check(datasec_id == 14U, "complex datasec id");
    check(enum_id == 15U, "complex enum id");
    check(fwd_id == 16U, "complex fwd id");
    check(decl_tag_id == 17U, "complex decl tag id");
    check(type_tag_id == 18U, "complex type tag id");
    check(float_id == 19U, "complex float id");
    check(enum64_id == 20U, "complex enum64 id");
    check(const_id == 21U, "complex const id");
    check(volatile_id == 22U, "complex volatile id");
    check(restrict_id == 23U, "complex restrict id");

    return builder.finish();
}

void test_valid_and_headers()
{
    const std::vector<std::uint8_t> complex = make_valid_complex();
    expect_ok("valid complex BTF (all 19 kinds)", complex, 23U);

    std::vector<std::uint8_t> missing_nul = complex;
    missing_nul.back() = static_cast<std::uint8_t>('X');
    expect_status("string table missing trailing NUL", missing_nul,
                  btf_audit::Status::MissingStringTerminator);

    std::vector<std::uint8_t> bad_name = make_single_int();
    const std::uint32_t string_length = get_u32(bad_name, 20U);
    set_u32(bad_name, 24U, string_length);
    expect_status("type name_off equals str_len", bad_name,
                  btf_audit::Status::InvalidStringOffset);

    std::vector<std::uint8_t> truncated = make_single_int();
    const std::uint32_t original_type_length = get_u32(truncated, 12U);
    set_u32(truncated, 12U, original_type_length - 4U);
    expect_status("truncated INT payload", truncated,
                  btf_audit::Status::TruncatedTypePayload);

    std::vector<std::uint8_t> overlap = make_single_int();
    set_u32(overlap, 16U, 0U);
    expect_status("type/string section overlap", overlap,
                  btf_audit::Status::SectionOverlap);

    std::vector<std::uint8_t> reserved = make_single_int();
    set_u32(reserved, 28U, (1U << 24U) | (1U << 29U));
    expect_status("reserved info bit", reserved,
                  btf_audit::Status::ReservedInfoBits);

    std::vector<std::uint8_t> bad_magic = make_single_int();
    bad_magic[0] = 0U;
    expect_status("bad magic", bad_magic, btf_audit::Status::BadMagic);
}

void test_reference_cycles()
{
    {
        BtfBuilder builder;
        const std::uint32_t id = builder.add_typedef("self_t", 1U);
        check(id == 1U, "typedef self id");
        expect_status("TYPEDEF self cycle", builder.finish(),
                      btf_audit::Status::ValueDependencyCycle);
    }
    {
        BtfBuilder builder;
        const std::uint32_t first = builder.add_typedef("first_t", 2U);
        const std::uint32_t second = builder.add_typedef("second_t", 1U);
        check(first == 1U && second == 2U, "typedef mutual ids");
        expect_status("TYPEDEF mutual cycle", builder.finish(),
                      btf_audit::Status::ValueDependencyCycle);
    }
    {
        BtfBuilder builder;
        const std::uint32_t id = builder.add_struct(
            "self_struct", 8U,
            {Member{builder.add_string("self"), 1U, 0U, 0U}});
        check(id == 1U, "struct self id");
        expect_status("STRUCT direct self containment", builder.finish(),
                      btf_audit::Status::ValueDependencyCycle);
    }
    {
        BtfBuilder builder;
        const std::uint32_t outer = builder.add_struct(
            "outer", 8U,
            {Member{builder.add_string("array"), 2U, 0U, 0U}});
        const std::uint32_t array =
            builder.add_array("array", 3U, 4U, 1U);
        const std::uint32_t inner = builder.add_union(
            "inner", 8U,
            {Member{builder.add_string("outer"), 1U, 0U, 0U}},
            true);
        const std::uint32_t int_id =
            builder.add_int("int", 4U, 32U, 0U, 1U);
        check(outer == 1U && array == 2U && inner == 3U && int_id == 4U,
              "indirect cycle ids");
        expect_status("STRUCT -> ARRAY -> UNION value cycle",
                      builder.finish(),
                      btf_audit::Status::ValueDependencyCycle);
    }
    {
        BtfBuilder builder;
        const std::uint32_t node = builder.add_struct(
            "node", 8U,
            {Member{builder.add_string("next"), 2U, 0U, 0U}});
        const std::uint32_t pointer = builder.add_ptr("node_ptr", 1U);
        check(node == 1U && pointer == 2U, "pointer self ids");
        expect_ok("PTR self-reference is legal", builder.finish(), 2U);
    }
}

void test_references_and_bits()
{
    {
        BtfBuilder builder;
        builder.add_int("int", 4U, 32U, 0U, 1U);
        const std::uint32_t struct_id = builder.add_struct(
            "bad", 8U,
            {Member{builder.add_string("void_member"), 0U, 0U, 0U}});
        check(struct_id == 2U, "void member id");
        expect_status("STRUCT member references void", builder.finish(),
                      btf_audit::Status::VoidTypeReference);
    }
    {
        BtfBuilder builder;
        const std::uint32_t int_id =
            builder.add_int("int", 4U, 32U, 0U, 1U);
        const std::uint32_t array_id =
            builder.add_array("bad_array", 0U, int_id, 1U);
        check(array_id == 2U, "void array id");
        expect_status("ARRAY element references void", builder.finish(),
                      btf_audit::Status::VoidTypeReference);
    }
    {
        BtfBuilder builder;
        const std::uint32_t pointer_id = builder.add_ptr("void_ptr", 0U);
        check(pointer_id == 1U, "void pointer id");
        expect_ok("pointer to void is legal", builder.finish(), 1U);
    }
    {
        BtfBuilder builder;
        builder.add_int("int", 4U, 0U, 0U, 1U);
        expect_status("INT nr_bits zero", builder.finish(),
                      btf_audit::Status::InvalidIntBits);
    }
    {
        BtfBuilder builder;
        builder.add_int("int", 4U, 33U, 0U, 1U);
        expect_status("INT nr_bits exceeds storage", builder.finish(),
                      btf_audit::Status::IntegerBitOverflow);
    }
    {
        BtfBuilder builder;
        builder.add_int("int", 4U, 1U, 32U, 1U);
        expect_status("INT offset plus bits overflow", builder.finish(),
                      btf_audit::Status::IntegerBitOverflow);
    }
}

void test_struct_and_array_bounds()
{
    {
        BtfBuilder builder;
        const std::uint32_t int_id =
            builder.add_int("u32", 4U, 32U, 0U, 0U);
        const std::uint32_t struct_id = builder.add_struct(
            "bits", 4U,
            {Member{builder.add_string("wide"), int_id, 24U, 16U}},
            true);
        check(struct_id == 2U, "bitfield id");
        expect_status("STRUCT kflag bitfield exceeds tail",
                      builder.finish(),
                      btf_audit::Status::StructLayoutError);
    }
    {
        BtfBuilder builder;
        const std::uint32_t int_id =
            builder.add_int("u32", 4U, 32U, 0U, 0U);
        builder.add_struct(
            "nested", 4U,
            {Member{builder.add_string("member"), int_id, 32U, 0U}});
        expect_status("STRUCT non-bitfield member exceeds tail",
                      builder.finish(),
                      btf_audit::Status::StructLayoutError);
    }
    {
        BtfBuilder builder;
        const std::uint32_t int_id =
            builder.add_int("u32", 4U, 32U, 0U, 0U);
        builder.add_struct(
            "overlap", 8U,
            {
                Member{builder.add_string("first"), int_id, 0U, 0U},
                Member{builder.add_string("second"), int_id, 16U, 0U},
            });
        expect_status("STRUCT members overlap", builder.finish(),
                      btf_audit::Status::StructLayoutError);
    }
    {
        BtfBuilder builder;
        const std::uint32_t huge_int = builder.add_int(
            "huge_int", 0xFFFFFFFFU, 32U, 0U, 0U);
        const std::uint32_t array_id = builder.add_array(
            "overflow", huge_int, huge_int, 0xFFFFFFFFU);
        check(array_id == 2U, "overflow array id");
        expect_status("ARRAY nelems * element size overflow",
                      builder.finish(),
                      btf_audit::Status::SizeOverflow);
    }
}

void test_datasec()
{
    {
        BtfBuilder builder;
        const std::uint32_t int_id =
            builder.add_int("u32", 4U, 32U, 0U, 0U);
        const std::uint32_t first =
            builder.add_var("first", int_id, 1U);
        const std::uint32_t second =
            builder.add_var("second", int_id, 1U);
        builder.add_datasec(
            "overlap", 8U,
            {
                SecInfo{first, 0U, 4U},
                SecInfo{second, 2U, 4U},
            });
        expect_status("DATASEC variable overlap", builder.finish(),
                      btf_audit::Status::DatasecOverlap);
    }
    {
        BtfBuilder builder;
        const std::uint32_t int_id =
            builder.add_int("u32", 4U, 32U, 0U, 0U);
        const std::uint32_t variable =
            builder.add_var("variable", int_id, 1U);
        builder.add_datasec(
            "out_of_bounds", 8U,
            {SecInfo{variable, 6U, 4U}});
        expect_status("DATASEC variable outside section",
                      builder.finish(),
                      btf_audit::Status::DatasecBounds);
    }
    {
        BtfBuilder builder;
        const std::uint32_t int_id =
            builder.add_int("u32", 4U, 32U, 0U, 0U);
        const std::uint32_t first =
            builder.add_var("first", int_id, 1U);
        const std::uint32_t second =
            builder.add_var("second", int_id, 1U);
        builder.add_datasec(
            "adjacent", 8U,
            {
                SecInfo{first, 0U, 4U},
                SecInfo{second, 4U, 4U},
            });
        expect_ok("DATASEC adjacent variables", builder.finish(), 4U);
    }
}

}  // namespace

int main()
{
    test_valid_and_headers();
    test_reference_cycles();
    test_references_and_bits();
    test_struct_and_array_bounds();
    test_datasec();

    if (failures != 0) {
        std::cerr << failures << " of " << checks << " checks failed\n";
        return 1;
    }
    std::cout << checks << " checks passed\n";
    return 0;
}
