#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include "test_helpers.hpp"

using namespace amf3_test;
using amf3::ErrorCode;

namespace {

void writeInlineString(amf3::ByteWriter& writer, const std::string& text) {
    writer.writeU29((static_cast<std::uint32_t>(text.size()) << 1) | 0x1u);
    writer.writeBytes(text);
}

// Builds `levels` nested single-element arrays terminated by an Undefined.
Bytes nestedArrayBomb(int levels) {
    amf3::ByteWriter w;
    for (int i = 0; i < levels; ++i) {
        w.writeU8(amf3::markers::STREAMING_ARRAY);
        w.writeU29((1u << 1) | 0x1u);
        w.writeU8(0x01);
    }
    w.writeU8(amf3::markers::STREAMING_UNDEFINED);
    return w.buffer();
}

std::uint32_t xorshift32(std::uint32_t& state) {
    state ^= state << 13;
    state ^= state >> 17;
    state ^= state << 5;
    return state;
}

}  // namespace

TEST_CASE(Attack_String_Table_Reference_OutOfRange) {
    CHECK_THROWS_CODE(parseHex("0600"), ErrorCode::ReferenceOutOfRange);  // index 0, empty table
    CHECK_THROWS_CODE(parseHex("0602"), ErrorCode::ReferenceOutOfRange);  // index 1
    CHECK_THROWS_CODE(parseHex("0604"), ErrorCode::ReferenceOutOfRange);  // index 2
    // Reference nested inside an array: the empty-assoc terminator occupies
    // string index 0, so index 1 is already out of range.
    CHECK_THROWS_CODE(parseHex("0903010602"), ErrorCode::ReferenceOutOfRange);
}

TEST_CASE(Attack_Object_Table_Reference_OutOfRange) {
    CHECK_THROWS_CODE(parseHex("0900"), ErrorCode::ReferenceOutOfRange);  // Array ref idx 0
    CHECK_THROWS_CODE(parseHex("0902"), ErrorCode::ReferenceOutOfRange);  // Array ref idx 1
    CHECK_THROWS_CODE(parseHex("0a00"), ErrorCode::ReferenceOutOfRange);  // Object ref idx 0
    CHECK_THROWS_CODE(parseHex("0802"), ErrorCode::ReferenceOutOfRange);  // Date ref idx 1
    CHECK_THROWS_CODE(parseHex("0c02"), ErrorCode::ReferenceOutOfRange);  // ByteArray ref
    CHECK_THROWS_CODE(parseHex("0d02"), ErrorCode::ReferenceOutOfRange);  // VectorInt ref
    CHECK_THROWS_CODE(parseHex("0f02"), ErrorCode::ReferenceOutOfRange);  // VectorDouble ref
    CHECK_THROWS_CODE(parseHex("1002"), ErrorCode::ReferenceOutOfRange);  // VectorObject ref
    CHECK_THROWS_CODE(parseHex("1102"), ErrorCode::ReferenceOutOfRange);  // Dictionary ref
}

TEST_CASE(Attack_Traits_Table_Reference_OutOfRange) {
    // Object header with low bits 01 => traits reference index = header >> 2.
    CHECK_THROWS_CODE(parseHex("0a01"), ErrorCode::ReferenceOutOfRange);  // traits idx 0
    CHECK_THROWS_CODE(parseHex("0a15"), ErrorCode::ReferenceOutOfRange);  // header 0x15 -> idx 5
    CHECK_THROWS_CODE(parseHex("0a808001"), ErrorCode::ReferenceOutOfRange);  // large traits idx
}

TEST_CASE(Attack_Self_Reference_Cycle_Array) {
    // Array[count=1] { "" assoc end; dense[0] = Array ref #0 (itself, Building) }
    CHECK_THROWS_CODE(parseHex("0903010900"), ErrorCode::CyclicReference);

    // Same cycle reached through a Vector<Object> element.
    amf3::ByteWriter w;
    w.writeU8(amf3::markers::STREAMING_VECTOR_OBJECT);
    w.writeU29((1u << 1) | 0x1u);
    w.writeU8(0x00);
    w.writeU8(amf3::markers::STREAMING_ARRAY);
    w.writeU29((1u << 1) | 0x1u);
    w.writeU8(0x01);
    // Object table: VectorObject is index 0 (still Building); the inner Array
    // is index 1.  Header 0x00 is an object reference to index 0 = ancestor.
    w.writeU8(amf3::markers::STREAMING_ARRAY).writeU29(0x00);
    CHECK_THROWS_CODE(parseBytes(w.buffer()), ErrorCode::CyclicReference);
}

TEST_CASE(Attack_Ancestor_Object_Cycle_Through_Dynamic_Key) {
    // Dynamic object with key "self" whose value is an object reference to the
    // object currently being constructed (object table index 0).
    const Bytes payload = fromHex("0a0b010973656c660a00");
    amf3::ParseOutcome outcome = amf3::parseSafe(payload);
    CHECK(!outcome.ok);
    CHECK_EQ(outcome.error.code, ErrorCode::CyclicReference);
}

TEST_CASE(Attack_Traits_Member_Count_Over_Budget) {
    amf3::ByteWriter w;
    w.writeU8(amf3::markers::STREAMING_OBJECT);
    w.writeU29((100000u << 4) | 0x03u);  // 100000 sealed members
    CHECK_THROWS_CODE(parseBytes(w.buffer()), ErrorCode::TraitCountExceeded);

    amf3::ParseOptions tight;
    tight.maxTraitMembers = 2;
    amf3::ByteWriter w2;
    w2.writeU8(amf3::markers::STREAMING_OBJECT);
    w2.writeU29((5u << 4) | 0x03u);
    CHECK_THROWS_CODE(parseBytes(w2.buffer(), tight), ErrorCode::TraitCountExceeded);

    // Hostile preset caps traits at 256.
    CHECK_THROWS_CODE(parseBytes(w.buffer(), amf3::ParseOptions::hostile()),
                      ErrorCode::TraitCountExceeded);
}

TEST_CASE(Attack_Forged_Huge_Vector_Rejected_Before_Allocation) {
    // VectorDouble with U29 header 0xFFFFFFFF => count 268,435,455 and no body.
    CHECK_THROWS_CODE(parseHex("0fffffffff00"), ErrorCode::LimitExceeded);
    // VectorUInt with the same forged count.
    CHECK_THROWS_CODE(parseHex("0effffffff"), ErrorCode::LimitExceeded);
    // Even with the member cap relaxed, the declared stride bytes exceed input.
    amf3::ParseOptions relaxedCap;
    relaxedCap.maxContainerMembers = 0xFFFFFFFFu;
    CHECK_THROWS_CODE(parseHex("0fffffffff00", relaxedCap), ErrorCode::TruncatedInput);
    // Hostile preset rejects the same bomb.
    CHECK_THROWS_CODE(parseHex("0fffffffff00", amf3::ParseOptions::hostile()),
                      ErrorCode::LimitExceeded);
}

TEST_CASE(Attack_Nested_Container_Bomb_Depth_Cap) {
    const Bytes bomb500 = nestedArrayBomb(500);
    CHECK_THROWS_CODE(parseBytes(bomb500), ErrorCode::LimitExceeded);
    CHECK_THROWS_CODE(parseBytes(bomb500, amf3::ParseOptions::hostile()),
                      ErrorCode::LimitExceeded);

    amf3::ParseOptions depth10;
    depth10.maxDepth = 10;
    CHECK_THROWS_CODE(parseBytes(nestedArrayBomb(30), depth10), ErrorCode::LimitExceeded);

    // A shallow chain still passes under the default budget.
    const amf3::Value shallow = parseBytes(nestedArrayBomb(20));
    CHECK(shallow.type == amf3::Type::Array);
}

TEST_CASE(Attack_Total_Node_Budget_Amplification) {
    amf3::ByteWriter w;
    w.writeU8(amf3::markers::STREAMING_ARRAY);
    w.writeU29((200u << 1) | 0x1u);
    w.writeU8(0x01);
    for (int i = 0; i < 200; ++i) {
        w.writeU8(amf3::markers::STREAMING_INTEGER).writeU29(0);
    }
    amf3::ParseOptions tight;
    tight.maxNodes = 100;
    CHECK_THROWS_CODE(parseBytes(w.buffer(), tight), ErrorCode::LimitExceeded);
}

TEST_CASE(Attack_Duplicate_Dynamic_Keys_Rejected) {
    amf3::ByteWriter w;
    w.writeU8(amf3::markers::STREAMING_OBJECT);
    w.writeU29(0x0Bu);  // inline traits, dynamic, zero sealed
    w.writeU8(0x01);    // empty class name
    writeInlineString(w, "k");
    w.writeU8(amf3::markers::STREAMING_INTEGER).writeU29(1);
    writeInlineString(w, "k");  // duplicate
    w.writeU8(amf3::markers::STREAMING_INTEGER).writeU29(2);
    w.writeU8(0x01);
    CHECK_THROWS_CODE(parseBytes(w.buffer()), ErrorCode::DuplicateKey);

    // Dynamic key colliding with a sealed trait name.
    amf3::ByteWriter w2;
    w2.writeU8(amf3::markers::STREAMING_OBJECT);
    w2.writeU29((1u << 4) | 0x08u | 0x03u);  // 1 sealed + dynamic
    w2.writeU8(0x01);
    writeInlineString(w2, "k");
    w2.writeU8(amf3::markers::STREAMING_INTEGER).writeU29(1);  // sealed value
    writeInlineString(w2, "k");                                 // dynamic collision
    w2.writeU8(amf3::markers::STREAMING_INTEGER).writeU29(2);
    w2.writeU8(0x01);
    CHECK_THROWS_CODE(parseBytes(w2.buffer()), ErrorCode::DuplicateKey);
}

TEST_CASE(Attack_Nul_Byte_Key_Name_Smuggling_Rejected) {
    amf3::ByteWriter w;
    w.writeU8(amf3::markers::STREAMING_OBJECT);
    w.writeU29(0x0Bu);
    w.writeU8(0x01);
    writeInlineString(w, std::string("a\0b", 3));  // NUL in dynamic key
    w.writeU8(amf3::markers::STREAMING_NULL);
    CHECK_THROWS_CODE(parseBytes(w.buffer()), ErrorCode::UnsafeKey);

    // NUL in a trait member name.
    amf3::ByteWriter w2;
    w2.writeU8(amf3::markers::STREAMING_OBJECT);
    w2.writeU29((1u << 4) | 0x03u);
    w2.writeU8(0x01);
    writeInlineString(w2, std::string("t\0n", 3));
    CHECK_THROWS_CODE(parseBytes(w2.buffer()), ErrorCode::UnsafeKey);

    // NUL in the class name.
    amf3::ByteWriter w3;
    w3.writeU8(amf3::markers::STREAMING_OBJECT);
    w3.writeU29(0x03u);
    writeInlineString(w3, std::string("C\0lass", 6));
    CHECK_THROWS_CODE(parseBytes(w3.buffer()), ErrorCode::UnsafeKey);
}

TEST_CASE(Attack_Duplicate_Dictionary_Key_Rejected) {
    amf3::ByteWriter w;
    w.writeU8(amf3::markers::STREAMING_DICTIONARY);
    w.writeU29((2u << 1) | 0x1u);
    w.writeU8(0x00);
    w.writeU8(amf3::markers::STREAMING_INTEGER).writeU29(1);
    w.writeU8(amf3::markers::STREAMING_STRING);
    writeInlineString(w, "a");
    w.writeU8(amf3::markers::STREAMING_INTEGER).writeU29(1);  // same key
    w.writeU8(amf3::markers::STREAMING_STRING);
    writeInlineString(w, "b");
    CHECK_THROWS_CODE(parseBytes(w.buffer()), ErrorCode::DuplicateKey);
}

TEST_CASE(Attack_Externalizable_Default_Deny_And_Hostile) {
    // Externalizable object traits header (ext bit set, zero members) plus body.
    Bytes payload = fromHex("0a0707457874020a14");
    CHECK_THROWS_CODE(amf3::parse(payload), ErrorCode::ExternalizableDenied);
    CHECK_THROWS_CODE(amf3::parse(payload, amf3::ParseOptions::hostile()),
                      ErrorCode::ExternalizableDenied);

    // A registered handler is the only opt-in (covered positively in legal
    // tests); a handler that throws is surfaced as CallbackError.
    amf3::ParseOptions options;
    options.externalizableHandler =
        [](amf3::ExternalizableReader&, const amf3::ExternalizableContext&)
            -> std::shared_ptr<amf3::Value> {
        throw std::runtime_error("trusted codec boom");
    };
    CHECK_THROWS_CODE(amf3::parse(payload, options), ErrorCode::CallbackError);
}

TEST_CASE(Security_Large_Distinct_Dictionary_Uses_Linear_Key_Dedup) {
    // 5000 distinct integer keys: must parse quickly and keep every entry.
    const std::uint32_t entries = 5000;
    amf3::ByteWriter w;
    w.writeU8(amf3::markers::STREAMING_DICTIONARY);
    w.writeU29((entries << 1) | 0x1u);
    w.writeU8(0x00);
    for (std::uint32_t i = 0; i < entries; ++i) {
        w.writeU8(amf3::markers::STREAMING_INTEGER).writeU29(i);
        w.writeU8(amf3::markers::STREAMING_INTEGER).writeU29(i + 1);
    }
    const amf3::Value dict = parseBytes(w.buffer());
    CHECK(dict.type == amf3::Type::Dictionary);
    CHECK_EQ(dict.dictionary.size(), entries);
    CHECK_EQ(dict.dictionary[4999].key->integer, 4999);
    CHECK_EQ(dict.dictionary[4999].value->integer, 5000);
}

TEST_CASE(Security_Random_Mutation_Fuzz_Never_Escapes) {
    const std::vector<std::string> seeds = {
        "",
        "00",
        "01",
        "02",
        "03",
        "0401",
        "053ff0000000000000",
        "060b68656c6c6f",
        "0903010900",
        "0fffffffff00",
        "0a0b010973656c660a00",
        "0a1301037604050a010409",
        "0f05003ff00000000000004004000000000000",
    };

    std::uint32_t state = 0x12345678u;
    for (int iteration = 0; iteration < 4000; ++iteration) {
        Bytes candidate;
        if ((iteration & 1) == 0 && !seeds.empty()) {
            const std::string& seed = seeds[xorshift32(state) % seeds.size()];
            candidate = fromHex(seed);
            const std::size_t mutations = 1 + xorshift32(state) % 4;
            for (std::size_t m = 0; m < mutations && !candidate.empty(); ++m) {
                const std::size_t index = xorshift32(state) % candidate.size();
                candidate[index] = static_cast<std::uint8_t>(xorshift32(state));
            }
            if (xorshift32(state) & 1u) candidate.push_back(static_cast<std::uint8_t>(xorshift32(state)));
        } else {
            const std::size_t length = xorshift32(state) % 80;
            candidate.resize(length);
            for (std::uint8_t& byte : candidate) {
                byte = static_cast<std::uint8_t>(xorshift32(state));
            }
        }

        for (const amf3::ParseOptions& options :
             {amf3::ParseOptions{}, amf3::ParseOptions::hostile()}) {
            try {
                (void)amf3::parse(candidate, options);
            } catch (const amf3::Amf3Error&) {
                // Expected: every malformed/hostile input is a typed rejection.
            }
        }
    }
}
