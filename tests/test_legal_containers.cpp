#include <cmath>
#include <vector>

#include "test_helpers.hpp"

using namespace amf3_test;

namespace {

void writeInlineString(amf3::ByteWriter& writer, const std::string& text) {
    writer.writeU29((static_cast<std::uint32_t>(text.size()) << 1) | 0x1u);
    writer.writeBytes(text);
}

void writeStringRef(amf3::ByteWriter& writer, std::uint32_t index) {
    writer.writeU29(index << 1);
}

}  // namespace

TEST_CASE(Legal_String_Table_Reuse) {
    amf3::ByteWriter writer;
    writer.writeU8(amf3::markers::STREAMING_ARRAY);
    writer.writeU29((4u << 1) | 0x1u);
    writer.writeU8(0x01);

    writer.writeU8(amf3::markers::STREAMING_STRING);
    writeInlineString(writer, "dup");
    writer.writeU8(amf3::markers::STREAMING_STRING);
    writeStringRef(writer, 1);

    writer.writeU8(amf3::markers::STREAMING_STRING);
    writeInlineString(writer, "x");
    writer.writeU8(amf3::markers::STREAMING_STRING);
    writeStringRef(writer, 2);

    const amf3::Value root = parseBytes(writer.buffer());
    CHECK(root.type == amf3::Type::Array);
    CHECK_EQ(root.dense.size(), 4u);
    CHECK_EQ(root.dense[0]->text, std::string("dup"));
    CHECK_EQ(root.dense[1]->text, std::string("dup"));
    CHECK_EQ(root.dense[2]->text, std::string("x"));
    CHECK_EQ(root.dense[3]->text, std::string("x"));
}

TEST_CASE(Legal_All_Types_With_Object_Table_Reuse) {
    amf3::ByteWriter w;
    w.writeU8(amf3::markers::STREAMING_ARRAY);
    const std::uint32_t denseCount = 17;
    w.writeU29((denseCount << 1) | 0x1u);
    w.writeU8(0x01);

    w.writeU8(amf3::markers::STREAMING_UNDEFINED);
    w.writeU8(amf3::markers::STREAMING_NULL);
    w.writeU8(amf3::markers::STREAMING_BOOLEAN_TRUE);
    w.writeU8(amf3::markers::STREAMING_BOOLEAN_FALSE);
    w.writeU8(amf3::markers::STREAMING_INTEGER).writeU29(42);
    w.writeU8(amf3::markers::STREAMING_DOUBLE).writeF64Be(3.5);

    w.writeU8(amf3::markers::STREAMING_STRING);
    writeInlineString(w, std::string("h\xc3\xa9llo", 6));
    w.writeU8(amf3::markers::STREAMING_XML_DOCUMENT);
    writeInlineString(w, "<a/>");

    w.writeU8(amf3::markers::STREAMING_DATE).writeU29(0x1).writeF64Be(0.0);

    w.writeU8(amf3::markers::STREAMING_BYTE_ARRAY);
    w.writeU29((3u << 1) | 0x1u).writeU8(0x01).writeU8(0x02).writeU8(0xFF);

    w.writeU8(amf3::markers::STREAMING_VECTOR_INT);
    w.writeU29((2u << 1) | 0x1u).writeU8(0x00).writeU29(1).writeU29(0x1FFFFFFFu);

    w.writeU8(amf3::markers::STREAMING_VECTOR_UINT);
    w.writeU29((2u << 1) | 0x1u).writeU8(0x00).writeU29(1).writeU29(2);

    w.writeU8(amf3::markers::STREAMING_VECTOR_DOUBLE);
    w.writeU29((2u << 1) | 0x1u).writeU8(0x00).writeF64Be(1.0).writeF64Be(2.5);

    w.writeU8(amf3::markers::STREAMING_VECTOR_OBJECT);
    w.writeU29((1u << 1) | 0x1u).writeU8(0x00)
        .writeU8(amf3::markers::STREAMING_NULL);

    w.writeU8(amf3::markers::STREAMING_DICTIONARY);
    w.writeU29((1u << 1) | 0x1u).writeU8(0x00);
    w.writeU8(amf3::markers::STREAMING_INTEGER).writeU29(1);
    w.writeU8(amf3::markers::STREAMING_STRING);
    writeInlineString(w, "one");

    w.writeU8(amf3::markers::STREAMING_ARRAY);
    w.writeU29((1u << 1) | 0x1u).writeU8(0x01);
    w.writeU8(amf3::markers::STREAMING_INTEGER).writeU29(7);

    w.writeU8(amf3::markers::STREAMING_ARRAY).writeU29(8u << 1);

    const amf3::Value root = parseBytes(w.buffer());
    CHECK(root.type == amf3::Type::Array);
    CHECK_EQ(root.dense.size(), denseCount);

    CHECK(root.dense[0]->type == amf3::Type::Undefined);
    CHECK(root.dense[1]->type == amf3::Type::Null);
    CHECK(root.dense[2]->type == amf3::Type::Boolean);
    CHECK(root.dense[2]->boolean);
    CHECK(root.dense[3]->type == amf3::Type::Boolean);
    CHECK(!root.dense[3]->boolean);
    CHECK(root.dense[4]->type == amf3::Type::Integer);
    CHECK_EQ(root.dense[4]->integer, 42);
    CHECK(root.dense[5]->type == amf3::Type::Double);
    CHECK(std::fabs(root.dense[5]->number - 3.5) < 1e-12);
    CHECK(root.dense[6]->type == amf3::Type::String);
    CHECK_EQ(root.dense[6]->text, std::string("h\xc3\xa9llo", 6));
    CHECK(root.dense[7]->type == amf3::Type::XmlDocument);
    CHECK_EQ(root.dense[7]->text, std::string("<a/>"));
    CHECK(root.dense[8]->type == amf3::Type::Date);
    CHECK_EQ(root.dense[8]->number, 0.0);
    CHECK(root.dense[9]->type == amf3::Type::ByteArray);
    const std::vector<std::uint8_t> expectedBytes{0x01, 0x02, 0xFF};
    CHECK(root.dense[9]->bytes == expectedBytes);
    CHECK(root.dense[10]->type == amf3::Type::VectorInt);
    const std::vector<std::int32_t> expectedInts{1, -1};
    CHECK(root.dense[10]->vectorInt == expectedInts);
    CHECK(root.dense[11]->type == amf3::Type::VectorUInt);
    const std::vector<std::uint32_t> expectedUints{1, 2};
    CHECK(root.dense[11]->vectorUInt == expectedUints);
    CHECK(root.dense[12]->type == amf3::Type::VectorDouble);
    CHECK_EQ(root.dense[12]->vectorDouble.size(), 2u);
    CHECK(std::fabs(root.dense[12]->vectorDouble[0] - 1.0) < 1e-12);
    CHECK(std::fabs(root.dense[12]->vectorDouble[1] - 2.5) < 1e-12);
    CHECK(root.dense[13]->type == amf3::Type::VectorObject);
    CHECK_EQ(root.dense[13]->vectorObject.size(), 1u);
    CHECK(root.dense[13]->vectorObject[0]->type == amf3::Type::Null);
    CHECK(root.dense[14]->type == amf3::Type::Dictionary);
    CHECK_EQ(root.dense[14]->dictionary.size(), 1u);
    CHECK(root.dense[14]->dictionary[0].key->type == amf3::Type::Integer);
    CHECK_EQ(root.dense[14]->dictionary[0].key->integer, 1);
    CHECK_EQ(root.dense[14]->dictionary[0].value->text, std::string("one"));

    CHECK(root.dense[15]->type == amf3::Type::Array);
    CHECK_EQ(root.dense[15]->dense.size(), 1u);
    CHECK_EQ(root.dense[15]->dense[0]->integer, 7);
    CHECK(root.dense[16]->type == amf3::Type::Array);
    CHECK(root.dense[15] == root.dense[16]);
    CHECK_EQ(root.dense[16]->dense[0]->integer, 7);
}

TEST_CASE(Legal_ByteArray_And_Date_Reference_Reuse) {
    amf3::ByteWriter w;
    w.writeU8(amf3::markers::STREAMING_ARRAY);
    w.writeU29((4u << 1) | 0x1u);
    w.writeU8(0x01);
    w.writeU8(amf3::markers::STREAMING_BYTE_ARRAY);
    w.writeU29((2u << 1) | 0x1u).writeU8(0xAA).writeU8(0xBB);
    w.writeU8(amf3::markers::STREAMING_DATE).writeU29(1).writeF64Be(123456789.0);
    w.writeU8(amf3::markers::STREAMING_BYTE_ARRAY).writeU29(1u << 1);
    w.writeU8(amf3::markers::STREAMING_DATE).writeU29(2u << 1);

    const amf3::Value root = parseBytes(w.buffer());
    CHECK_EQ(root.dense.size(), 4u);
    const std::vector<std::uint8_t> expectedReuseBytes{0xAA, 0xBB};
    CHECK(root.dense[0]->bytes == expectedReuseBytes);
    CHECK(std::fabs(root.dense[1]->number - 123456789.0) < 1e-6);
    CHECK(root.dense[2]->type == amf3::Type::ByteArray);
    CHECK(root.dense[0] == root.dense[2]);
    CHECK(root.dense[3]->type == amf3::Type::Date);
    CHECK(root.dense[1] == root.dense[3]);
}
