#include <cmath>
#include <memory>
#include <string>

#include "test_helpers.hpp"

using namespace amf3_test;

namespace {

void writeInlineString(amf3::ByteWriter& writer, const std::string& text) {
    writer.writeU29((static_cast<std::uint32_t>(text.size()) << 1) | 0x1u);
    writer.writeBytes(text);
}

}  // namespace

TEST_CASE(Legal_Object_Traits_Table_Reuse) {
    amf3::ByteWriter w;
    w.writeU8(amf3::markers::STREAMING_ARRAY);
    w.writeU29((2u << 1) | 0x1u);
    w.writeU8(0x01);

    w.writeU8(amf3::markers::STREAMING_OBJECT);
    w.writeU29((1u << 4) | 0x03u);
    w.writeU8(0x01);
    writeInlineString(w, "v");
    w.writeU8(amf3::markers::STREAMING_INTEGER).writeU29(5);

    w.writeU8(amf3::markers::STREAMING_OBJECT);
    w.writeU29((0u << 2) | 0x01u);
    w.writeU8(amf3::markers::STREAMING_INTEGER).writeU29(9);

    const amf3::Value root = parseBytes(w.buffer());
    CHECK(root.type == amf3::Type::Array);
    CHECK_EQ(root.dense.size(), 2u);
    CHECK(root.dense[0]->type == amf3::Type::Object);
    CHECK_EQ(root.dense[0]->sealedMembers.size(), 1u);
    CHECK_EQ(root.dense[0]->sealedMembers[0].first, std::string("v"));
    CHECK_EQ(root.dense[0]->sealedMembers[0].second->integer, 5);
    CHECK(root.dense[1]->type == amf3::Type::Object);
    CHECK_EQ(root.dense[1]->sealedMembers.size(), 1u);
    CHECK_EQ(root.dense[1]->sealedMembers[0].first, std::string("v"));
    CHECK_EQ(root.dense[1]->sealedMembers[0].second->integer, 9);
}

TEST_CASE(Legal_Typed_Dynamic_Object_With_Utf8_Keys) {
    amf3::ByteWriter w;
    w.writeU8(amf3::markers::STREAMING_OBJECT);
    w.writeU29((1u << 4) | 0x08u | 0x03u);
    writeInlineString(w, "com.example.User");
    writeInlineString(w, "id");
    w.writeU8(amf3::markers::STREAMING_INTEGER).writeU29(7);
    writeInlineString(w, "name");
    w.writeU8(amf3::markers::STREAMING_STRING);
    writeInlineString(w, std::string("\xe4\xb8\xad\xe6\x96\x87", 6));
    writeInlineString(w, "active");
    w.writeU8(amf3::markers::STREAMING_BOOLEAN_TRUE);
    w.writeU8(0x01);

    const amf3::Value object = parseBytes(w.buffer());
    CHECK(object.type == amf3::Type::Object);
    CHECK_EQ(object.className, std::string("com.example.User"));
    CHECK(object.isDynamic);
    CHECK_EQ(object.sealedMembers.size(), 1u);
    CHECK_EQ(object.sealedMembers[0].first, std::string("id"));
    CHECK_EQ(object.sealedMembers[0].second->integer, 7);
    CHECK_EQ(object.dynamicMembers.size(), 2u);
    CHECK_EQ(object.dynamicMembers[0].first, std::string("name"));
    CHECK_EQ(object.dynamicMembers[0].second->text,
             std::string("\xe4\xb8\xad\xe6\x96\x87", 6));
    CHECK_EQ(object.dynamicMembers[1].first, std::string("active"));
    CHECK(object.dynamicMembers[1].second->boolean);
}

TEST_CASE(Legal_Dictionary_Integer_Keys_And_Weak_Flag) {
    amf3::ByteWriter w;
    w.writeU8(amf3::markers::STREAMING_DICTIONARY);
    w.writeU29((2u << 1) | 0x1u);
    w.writeU8(0x01);
    w.writeU8(amf3::markers::STREAMING_INTEGER).writeU29(1);
    w.writeU8(amf3::markers::STREAMING_STRING);
    writeInlineString(w, "a");
    w.writeU8(amf3::markers::STREAMING_INTEGER).writeU29(2);
    w.writeU8(amf3::markers::STREAMING_DOUBLE).writeF64Be(2.0);

    const amf3::Value dict = parseBytes(w.buffer());
    CHECK(dict.type == amf3::Type::Dictionary);
    CHECK(dict.weakKeys);
    CHECK_EQ(dict.dictionary.size(), 2u);
    CHECK_EQ(dict.dictionary[0].key->integer, 1);
    CHECK_EQ(dict.dictionary[0].value->text, std::string("a"));
    CHECK_EQ(dict.dictionary[1].key->integer, 2);
    CHECK(std::fabs(dict.dictionary[1].value->number - 2.0) < 1e-12);
}

TEST_CASE(Legal_Externalizable_Registered_Decoder_Runs) {
    amf3::ParseOptions options;
    options.externalizableHandler =
        [](amf3::ExternalizableReader& reader,
           const amf3::ExternalizableContext& context) -> std::shared_ptr<amf3::Value> {
        CHECK_EQ(context.className, std::string("Ext"));
        CHECK(context.traitNames.empty());
        auto result = std::make_shared<amf3::Value>();
        result->type = amf3::Type::Array;
        const std::uint32_t count = reader.readU29();
        for (std::uint32_t i = 0; i < count; ++i) {
            auto item = std::make_shared<amf3::Value>();
            item->type = amf3::Type::Integer;
            item->integer = amf3::signExtendS29(reader.readU29());
            result->dense.push_back(item);
        }
        return result;
    };

    amf3::ByteWriter w;
    w.writeU8(amf3::markers::STREAMING_OBJECT);
    w.writeU29(0x07u);
    writeInlineString(w, "Ext");
    w.writeU29(2).writeU29(10).writeU29(20);

    const amf3::Value result = parseBytes(w.buffer(), options);
    CHECK(result.type == amf3::Type::Array);
    CHECK_EQ(result.dense.size(), 2u);
    CHECK_EQ(result.dense[0]->integer, 10);
    CHECK_EQ(result.dense[1]->integer, 20);
}

TEST_CASE(Legal_Moderate_Nesting_Within_Depth_Budget) {
    amf3::ByteWriter w;
    const int levels = 40;
    for (int level = 0; level < levels; ++level) {
        w.writeU8(amf3::markers::STREAMING_ARRAY);
        w.writeU29((1u << 1) | 0x1u);
        w.writeU8(0x01);
    }
    w.writeU8(amf3::markers::STREAMING_NULL);

    const amf3::Value root = parseBytes(w.buffer());
    std::shared_ptr<amf3::Value> current = std::make_shared<amf3::Value>(root);
    int descended = 0;
    while (current->type == amf3::Type::Array && !current->dense.empty()) {
        current = current->dense[0];
        ++descended;
    }
    CHECK_EQ(descended, levels);
    CHECK(current->type == amf3::Type::Null);

    amf3::ParseOutcome outcome = amf3::parseSafe(w.buffer());
    CHECK(outcome.ok);
    CHECK(!outcome.error);
    CHECK_EQ(outcome.consumed, w.buffer().size());
}
