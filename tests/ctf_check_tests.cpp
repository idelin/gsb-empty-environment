#include "ctfcheck/ctf_check.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

namespace {

using ctfcheck::ErrorCode;
using ctfcheck::Report;

enum Kind {
    Integer = 1,
    Float = 2,
    Pointer = 3,
    Array = 4,
    Function = 5,
    Struct = 6,
    Union = 7,
    Enum = 8,
    Forward = 9,
    Typedef = 10,
    Volatile = 11,
    Const = 12,
    Restrict = 13
};

void put16(std::vector<std::uint8_t>& out, std::size_t offset,
           std::uint16_t value, bool big) {
    if (out.size() < offset + 2) {
        out.resize(offset + 2);
    }
    if (big) {
        out[offset] = static_cast<std::uint8_t>(value >> 8);
        out[offset + 1] = static_cast<std::uint8_t>(value);
    } else {
        out[offset] = static_cast<std::uint8_t>(value);
        out[offset + 1] = static_cast<std::uint8_t>(value >> 8);
    }
}

void put32(std::vector<std::uint8_t>& out, std::size_t offset,
           std::uint32_t value, bool big) {
    if (out.size() < offset + 4) {
        out.resize(offset + 4);
    }
    if (big) {
        out[offset] = static_cast<std::uint8_t>(value >> 24);
        out[offset + 1] = static_cast<std::uint8_t>(value >> 16);
        out[offset + 2] = static_cast<std::uint8_t>(value >> 8);
        out[offset + 3] = static_cast<std::uint8_t>(value);
    } else {
        out[offset] = static_cast<std::uint8_t>(value);
        out[offset + 1] = static_cast<std::uint8_t>(value >> 8);
        out[offset + 2] = static_cast<std::uint8_t>(value >> 16);
        out[offset + 3] = static_cast<std::uint8_t>(value >> 24);
    }
}

void append16(std::vector<std::uint8_t>& out, std::uint16_t value, bool big) {
    put16(out, out.size(), value, big);
}

void append32(std::vector<std::uint8_t>& out, std::uint32_t value, bool big) {
    put32(out, out.size(), value, big);
}

struct Builder {
    Builder(bool version3, bool big_endian)
        : v3(version3), big(big_endian) {}

    bool v3;
    bool big;
    std::vector<std::uint8_t> strings{0};
    std::vector<std::uint8_t> labels;
    std::vector<std::uint8_t> objects;
    std::vector<std::uint8_t> functions;
    std::vector<std::uint8_t> types;

    std::uint32_t add_string(const std::string& value) {
        const std::uint32_t offset =
            static_cast<std::uint32_t>(strings.size());
        strings.insert(strings.end(), value.begin(), value.end());
        strings.push_back(0);
        return offset;
    }

    std::uint32_t info(Kind kind, bool isroot, std::uint32_t vlen) const {
        if (v3) {
            return (static_cast<std::uint32_t>(kind) << 26U) |
                   (isroot ? 0x02000000U : 0U) |
                   (vlen & 0x01ffffffU);
        }
        return (static_cast<std::uint32_t>(kind) << 11U) |
               (isroot ? 0x0400U : 0U) |
               (vlen & 0x03ffU);
    }

    void type_short(std::uint32_t name, Kind kind, bool isroot,
                    std::uint32_t vlen, std::uint32_t size_or_type) {
        append32(types, name, big);
        if (v3) {
            append32(types, info(kind, isroot, vlen), big);
            append32(types, size_or_type, big);
        } else {
            append16(types, static_cast<std::uint16_t>(info(kind, isroot, vlen)),
                     big);
            append16(types, static_cast<std::uint16_t>(size_or_type), big);
        }
    }

    void type_large(std::uint32_t name, Kind kind, bool isroot,
                    std::uint32_t vlen, std::uint64_t size) {
        append32(types, name, big);
        if (v3) {
            append32(types, info(kind, isroot, vlen), big);
            append32(types, 0xffffffffU, big);
            append32(types, static_cast<std::uint32_t>(size >> 32U), big);
            append32(types, static_cast<std::uint32_t>(size), big);
        } else {
            append16(types, static_cast<std::uint16_t>(info(kind, isroot, vlen)),
                     big);
            append16(types, 0xffffU, big);
            append32(types, static_cast<std::uint32_t>(size >> 32U), big);
            append32(types, static_cast<std::uint32_t>(size), big);
        }
    }

    void encoding(std::uint32_t value) { append32(types, value, big); }

    void member(std::uint32_t name, std::uint32_t type, std::uint32_t offset) {
        if (v3) {
            append32(types, name, big);
            append32(types, type, big);
            append32(types, offset, big);
        } else {
            append32(types, name, big);
            append16(types, static_cast<std::uint16_t>(type), big);
            append16(types, static_cast<std::uint16_t>(offset), big);
        }
    }

    void lmember(std::uint32_t name, std::uint32_t type, std::uint64_t offset) {
        if (v3) {
            append32(types, name, big);
            append32(types, type, big);
            append32(types, static_cast<std::uint32_t>(offset >> 32U), big);
            append32(types, static_cast<std::uint32_t>(offset), big);
        } else {
            append32(types, name, big);
            append16(types, static_cast<std::uint16_t>(type), big);
            append16(types, 0U, big);
            append32(types, static_cast<std::uint32_t>(offset >> 32U), big);
            append32(types, static_cast<std::uint32_t>(offset), big);
        }
    }

    void array(std::uint32_t contents, std::uint32_t index,
               std::uint32_t elements) {
        if (v3) {
            append32(types, contents, big);
            append32(types, index, big);
            append32(types, elements, big);
        } else {
            append16(types, static_cast<std::uint16_t>(contents), big);
            append16(types, static_cast<std::uint16_t>(index), big);
            append32(types, elements, big);
        }
    }

    void enum_entry(std::uint32_t name, std::int32_t value) {
        append32(types, name, big);
        append32(types, static_cast<std::uint32_t>(value), big);
    }

    void function_args(const std::vector<std::uint32_t>& args) {
        for (std::uint32_t arg : args) {
            if (v3) {
                append32(types, arg, big);
            } else {
                append16(types, static_cast<std::uint16_t>(arg), big);
            }
        }
        if (!v3 && (types.size() % 4U) == 2U) {
            append16(types, 0U, big);
        }
    }

    std::vector<std::uint8_t> build() const {
        const std::uint32_t lbloff = 0;
        const std::uint32_t objtoff =
            static_cast<std::uint32_t>(labels.size());
        const std::uint32_t funcoff =
            objtoff + static_cast<std::uint32_t>(objects.size());
        const std::uint32_t typeoff =
            funcoff + static_cast<std::uint32_t>(functions.size());
        const std::uint32_t stroff =
            typeoff + static_cast<std::uint32_t>(types.size());
        const std::uint32_t strlen =
            static_cast<std::uint32_t>(strings.size());

        std::vector<std::uint8_t> out(36, 0);
        put16(out, 0, 0xcff1, big);
        out[2] = v3 ? 3 : 2;
        out[3] = 0;
        put32(out, 4, 0, big);
        put32(out, 8, 0, big);
        put32(out, 12, lbloff, big);
        put32(out, 16, objtoff, big);
        put32(out, 20, funcoff, big);
        put32(out, 24, typeoff, big);
        put32(out, 28, stroff, big);
        put32(out, 32, strlen, big);

        out.insert(out.end(), labels.begin(), labels.end());
        out.insert(out.end(), objects.begin(), objects.end());
        out.insert(out.end(), functions.begin(), functions.end());
        out.insert(out.end(), types.begin(), types.end());
        out.insert(out.end(), strings.begin(), strings.end());
        return out;
    }
};

int failures = 0;

void expect(bool condition, const std::string& description) {
    if (!condition) {
        ++failures;
        std::fprintf(stderr, "FAIL: %s\n", description.c_str());
    }
}

void expect_code(const Report& report, ErrorCode code,
                 const std::string& description) {
    expect(report.has(code), description + " reports " +
                                  ctfcheck::error_code_name(code));
}

Builder pointer_list(bool v3, bool big) {
    Builder builder(v3, big);
    const std::uint32_t node = builder.add_string("node");
    const std::uint32_t data = builder.add_string("data");
    const std::uint32_t next = builder.add_string("next");
    const std::uint32_t int_name = builder.add_string("int");

    builder.type_short(node, Struct, true, 2, 16);
    builder.member(data, 2, 0);
    builder.member(next, 3, 64);

    builder.type_short(int_name, Integer, true, 0, 4);
    builder.encoding(0x01000004U);

    builder.type_short(0, Pointer, false, 0, 1);
    return builder;
}

void test_legal_v2_pointer_list() {
    const auto bytes = pointer_list(false, false).build();
    const Report report = ctfcheck::check(bytes);
    expect(report.accepted(), "legal v2 pointer linked list is accepted");
    expect(report.type_count == 3, "legal v2 type count is 3");
}

void test_legal_v3_pointer_list() {
    const auto bytes = pointer_list(true, false).build();
    const Report report = ctfcheck::check(bytes);
    expect(report.accepted(), "legal v3 pointer linked list is accepted");
    expect(report.type_count == 3, "legal v3 type count is 3");
}

void test_legal_big_endian_v2() {
    const auto bytes = pointer_list(false, true).build();
    const Report report = ctfcheck::check(bytes);
    expect(report.accepted(), "big-endian v2 pointer linked list is accepted");
    expect(!report.little_endian, "big-endian preamble is detected");
}

void test_legal_v2_function_padding() {
    Builder builder(false, false);
    const std::uint32_t int_name = builder.add_string("int");
    builder.type_short(int_name, Integer, true, 0, 4);
    builder.encoding(0x01000004U);
    builder.type_short(0, Function, false, 1, 1);
    builder.function_args({1U});
    const auto bytes = builder.build();
    const Report report = ctfcheck::check(bytes);
    expect(report.accepted(), "v2 function alignment padding is accepted");
    expect(report.type_count == 2, "v2 function fixture has two types");
}

void test_legal_arrays_and_enum() {
    Builder builder(true, false);
    const std::uint32_t int_name = builder.add_string("int");
    const std::uint32_t array_name = builder.add_string("array");
    const std::uint32_t enum_name = builder.add_string("enum");
    const std::uint32_t first = builder.add_string("first");
    const std::uint32_t second = builder.add_string("second");

    builder.type_short(int_name, Integer, true, 0, 4);
    builder.encoding(0x01000004U);
    builder.type_short(array_name, Array, true, 0, 0);
    builder.array(1, 1, 4);
    builder.type_short(enum_name, Enum, true, 2, 4);
    builder.enum_entry(first, 0);
    builder.enum_entry(second, 1);

    const Report report = ctfcheck::check(builder.build());
    expect(report.accepted(), "v3 array and enum tails are accepted");
    expect(report.type_count == 3, "array/enum fixture has three types");
}

void test_legal_v3_function() {
    Builder builder(true, false);
    const std::uint32_t int_name = builder.add_string("int");
    builder.type_short(int_name, Integer, true, 0, 4);
    builder.encoding(0x01000004U);
    builder.type_short(0, Function, false, 2, 1);
    builder.function_args({1U, 0U});
    const Report report = ctfcheck::check(builder.build());
    expect(report.accepted(), "v3 varargs function is accepted");
}

void test_legal_label_object_function_sections() {
    for (bool v3 : {false, true}) {
        Builder builder(v3, false);
        const std::uint32_t label_name = builder.add_string("label");
        const std::uint32_t int_name = builder.add_string("int");

        append32(builder.labels, label_name, false);
        append32(builder.labels, 1U, false);
        if (v3) {
            append32(builder.objects, 1U, false);
            append32(builder.functions, 1U, false);
        } else {
            append16(builder.objects, 1U, false);
            append16(builder.functions, 1U, false);
        }

        builder.type_short(int_name, Integer, true, 0, 4);
        builder.encoding(0x01000004U);

        const Report report = ctfcheck::check(builder.build());
        expect(report.accepted(),
               v3 ? "v3 label/object/function sections are accepted"
                  : "v2 label/object/function sections are accepted");
    }
}

void test_object_section_bad_id_rejected() {
    Builder builder(false, false);
    const std::uint32_t int_name = builder.add_string("int");
    const std::uint32_t label_name = builder.add_string("label");

    append32(builder.labels, label_name, false);
    append32(builder.labels, 1U, false);
    append16(builder.objects, 9U, false);
    append16(builder.functions, 0U, false);
    builder.type_short(int_name, Integer, true, 0, 4);
    builder.encoding(0x01000004U);

    const Report report = ctfcheck::check(builder.build());
    expect(!report.accepted(), "object section type ID is range checked");
    expect_code(report, ErrorCode::TypeIdOutOfRange, "object section ID");
}

void test_legal_long_members_v2() {
    Builder builder(false, false);
    const std::uint32_t node = builder.add_string("node");
    const std::uint32_t member_name = builder.add_string("member");
    const std::uint32_t int_name = builder.add_string("int");

    builder.type_large(node, Struct, true, 1, 65536ULL);
    builder.lmember(member_name, 2, 0);
    builder.type_short(int_name, Integer, true, 0, 4);
    builder.encoding(0x01000004U);

    const Report report = ctfcheck::check(builder.build());
    expect(report.accepted(), "v2 large type and lmember are accepted");
}

void test_legal_long_members_v3() {
    Builder builder(true, false);
    const std::uint32_t node = builder.add_string("node");
    const std::uint32_t member_name = builder.add_string("member");
    const std::uint32_t int_name = builder.add_string("int");

    builder.type_large(node, Struct, true, 1, 0x100000000ULL);
    builder.lmember(member_name, 2, 0);
    builder.type_short(int_name, Integer, true, 0, 4);
    builder.encoding(0x01000004U);

    const Report report = ctfcheck::check(builder.build());
    expect(report.accepted(), "v3 large type and lmember are accepted");
}

void test_section_order_rejected() {
    auto bytes = pointer_list(false, false).build();
    put32(bytes, 12, 4, false);
    put32(bytes, 16, 0, false);
    const Report report = ctfcheck::check(bytes);
    expect(!report.accepted(), "inverted section offsets are rejected");
    expect_code(report, ErrorCode::SectionOrder, "inverted sections");
}

void test_section_alignment_rejected() {
    auto bytes = pointer_list(false, false).build();
    put32(bytes, 24, 2, false);
    const Report report = ctfcheck::check(bytes);
    expect(!report.accepted(), "misaligned type section is rejected");
    expect_code(report, ErrorCode::SectionAlignment, "misaligned type section");
}

void test_string_segment_overflow_rejected() {
    auto bytes = pointer_list(false, false).build();
    put32(bytes, 28, 0xffffffffU, false);
    put32(bytes, 32, 2U, false);
    const Report report = ctfcheck::check(bytes);
    expect(!report.accepted(), "32-bit string segment overflow is rejected");
    expect_code(report, ErrorCode::SegmentOverflow, "string segment overflow");
}

void test_vlen_overrun_rejected_v2() {
    Builder builder(false, false);
    builder.type_short(0, Struct, false, 1023U, 8);
    const Report report = ctfcheck::check(builder.build());
    expect(!report.accepted(), "v2 max vlen cannot overrun type section");
    expect_code(report, ErrorCode::TypeDataOutOfBounds, "v2 vlen overrun");
}

void test_vlen_overrun_rejected_v3() {
    Builder builder(true, false);
    builder.type_short(0, Struct, false, 0x01ffffffU, 8);
    const Report report = ctfcheck::check(builder.build());
    expect(!report.accepted(), "v3 max vlen cannot overrun type section");
    expect_code(report, ErrorCode::TypeDataOutOfBounds, "v3 vlen overrun");
}

void test_undefined_kind_rejected() {
    Builder builder(true, false);
    builder.type_short(0, static_cast<Kind>(14), false, 0, 0);
    const Report report = ctfcheck::check(builder.build());
    expect(!report.accepted(), "undefined kind is rejected");
    expect_code(report, ErrorCode::InvalidTypeKind, "undefined kind");
}

void test_typedef_cycle_rejected() {
    Builder builder(false, false);
    builder.type_short(0, Typedef, false, 0, 2);
    builder.type_short(0, Const, false, 0, 1);
    const Report report = ctfcheck::check(builder.build());
    expect(!report.accepted(), "typedef/const cycle is rejected");
    expect_code(report, ErrorCode::TypeCycle, "typedef/const cycle");
    const auto cycle = std::find_if(
        report.findings.begin(), report.findings.end(),
        [](const ctfcheck::Finding& finding) {
            return finding.code == ErrorCode::TypeCycle;
        });
    expect(cycle != report.findings.end() && cycle->type_id != 0,
           "cycle finding carries a type ID");
}

void test_value_containment_cycle_rejected() {
    Builder builder(true, false);
    builder.type_short(0, Struct, false, 1, 8);
    builder.member(0, 2, 0);
    builder.type_short(0, Struct, false, 1, 8);
    builder.member(0, 1, 0);
    const Report report = ctfcheck::check(builder.build());
    expect(!report.accepted(), "struct value containment cycle is rejected");
    expect_code(report, ErrorCode::TypeCycle, "struct value cycle");
}

void test_pointer_self_reference_is_legal() {
    Builder builder(true, false);
    builder.type_short(0, Pointer, false, 0, 1);
    const Report report = ctfcheck::check(builder.build());
    expect(report.accepted(), "pointer self-reference is not a value cycle");
}

void test_out_of_range_id_rejected() {
    Builder builder(false, false);
    builder.type_short(0, Pointer, false, 0, 9);
    const Report report = ctfcheck::check(builder.build());
    expect(!report.accepted(), "out-of-range type ID is rejected");
    expect_code(report, ErrorCode::TypeIdOutOfRange, "pointer ID 9");
}

void test_string_offset_out_of_range_rejected() {
    Builder builder(false, false);
    builder.type_short(77, Integer, true, 0, 4);
    builder.encoding(0);
    const Report report = ctfcheck::check(builder.build());
    expect(!report.accepted(), "string offset outside table is rejected");
    expect_code(report, ErrorCode::StringOffsetOutOfRange, "type name offset");
}

void test_missing_nul_rejected() {
    Builder builder(false, false);
    builder.type_short(0, Integer, true, 0, 4);
    builder.encoding(0);
    builder.strings = {'X'};
    const Report report = ctfcheck::check(builder.build());
    expect(!report.accepted(), "missing NUL termination is rejected");
    expect(report.has(ErrorCode::StringMissingTerminator) ||
               report.has(ErrorCode::StringTableMissingTerminator),
           "missing NUL reports a string termination error");
    expect(!report.findings.empty() &&
               (report.findings.front().type_id != 0 ||
                report.findings.front().offset != 0),
           "string finding carries an offset");
}

void test_missing_table_tail_nul_rejected() {
    Builder builder(false, false);
    const std::uint32_t int_name = builder.add_string("int");
    builder.type_short(int_name, Integer, true, 0, 4);
    builder.encoding(0);
    builder.strings.push_back('X');
    const Report report = ctfcheck::check(builder.build());
    expect(!report.accepted(), "non-NUL string table tail is rejected");
    expect_code(report, ErrorCode::StringTableMissingTerminator,
                "string table tail");
}

void test_residual_bytes_rejected() {
    Builder builder(false, false);
    builder.type_short(0, Integer, true, 0, 4);
    builder.encoding(0);
    builder.types.push_back(0x7f);
    const Report report = ctfcheck::check(builder.build());
    expect(!report.accepted(), "residual type-section bytes are rejected");
    expect_code(report, ErrorCode::ResidualBytes, "residual type bytes");
}

void test_truncated_input_rejected() {
    const std::vector<std::uint8_t> bytes{0xf1, 0xcf, 0x02};
    const Report report = ctfcheck::check(bytes);
    expect(!report.accepted(), "truncated preamble is rejected");
    expect_code(report, ErrorCode::TruncatedInput, "truncated input");
}

void test_bad_magic_rejected() {
    std::vector<std::uint8_t> bytes(36, 0);
    bytes[0] = 0x12;
    bytes[1] = 0x34;
    const Report report = ctfcheck::check(bytes);
    expect(!report.accepted(), "bad magic is rejected");
    expect_code(report, ErrorCode::InvalidMagic, "bad magic");
}

void test_truncation_and_mutation_sweep() {
    const auto base = pointer_list(true, false).build();
    for (std::size_t length = 0; length <= base.size(); ++length) {
        const Report report = ctfcheck::check(base.data(), length);
        if (length < base.size()) {
            expect(!report.accepted(), "truncated container is rejected");
        }
    }

    std::uint32_t state = 0x12345678U;
    for (int iteration = 0; iteration < 2000; ++iteration) {
        std::vector<std::uint8_t> mutated = base;
        state ^= state << 13U;
        state ^= state >> 17U;
        state ^= state << 5U;
        const std::size_t offset = state % mutated.size();
        mutated[offset] ^= static_cast<std::uint8_t>(state >> 24U);
        (void)ctfcheck::check(mutated);
    }
}

} // namespace

int main() {
    test_legal_v2_pointer_list();
    test_legal_v3_pointer_list();
    test_legal_big_endian_v2();
    test_legal_v2_function_padding();
    test_legal_arrays_and_enum();
    test_legal_v3_function();
    test_legal_label_object_function_sections();
    test_object_section_bad_id_rejected();
    test_legal_long_members_v2();
    test_legal_long_members_v3();
    test_section_order_rejected();
    test_section_alignment_rejected();
    test_string_segment_overflow_rejected();
    test_vlen_overrun_rejected_v2();
    test_vlen_overrun_rejected_v3();
    test_undefined_kind_rejected();
    test_typedef_cycle_rejected();
    test_value_containment_cycle_rejected();
    test_pointer_self_reference_is_legal();
    test_out_of_range_id_rejected();
    test_string_offset_out_of_range_rejected();
    test_missing_nul_rejected();
    test_missing_table_tail_nul_rejected();
    test_residual_bytes_rejected();
    test_truncated_input_rejected();
    test_bad_magic_rejected();
    test_truncation_and_mutation_sweep();

    if (failures != 0) {
        std::fprintf(stderr, "%d test checks failed\n", failures);
        return EXIT_FAILURE;
    }
    std::printf("all CTF checker tests passed\n");
    return EXIT_SUCCESS;
}
