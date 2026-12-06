#include <cmath>
#include <memory>
#include <string>

#include "test_helpers.hpp"

using namespace amf3_test;

namespace {

std::shared_ptr<amf3::Value> intValue(std::int32_t v) {
    auto node = std::make_shared<amf3::Value>();
    node->type = amf3::Type::Integer;
    node->integer = v;
    return node;
}

std::shared_ptr<amf3::Value> stringValue(const std::string& text) {
    auto node = std::make_shared<amf3::Value>();
    node->type = amf3::Type::String;
    node->text = text;
    return node;
}

amf3::Value buildRichTree() {
    auto sharedPoint = std::make_shared<amf3::Value>();
    sharedPoint->type = amf3::Type::Object;
    sharedPoint->className = "Point";
    sharedPoint->sealedMembers.emplace_back("x", intValue(1));
    sharedPoint->sealedMembers.emplace_back("y", intValue(2));
    sharedPoint->isDynamic = true;
    sharedPoint->dynamicMembers.emplace_back("label", stringValue("p"));

    auto nestedArray = std::make_shared<amf3::Value>();
    nestedArray->type = amf3::Type::Array;
    nestedArray->dense.push_back(intValue(9));

    auto doubles = std::make_shared<amf3::Value>();
    doubles->type = amf3::Type::VectorDouble;
    doubles->vectorDouble = {1.5, 2.5};

    auto dictionary = std::make_shared<amf3::Value>();
    dictionary->type = amf3::Type::Dictionary;
    dictionary->dictionary.push_back(
        amf3::Value::DictionaryEntry{intValue(1), stringValue("one")});

    auto bytes = std::make_shared<amf3::Value>();
    bytes->type = amf3::Type::ByteArray;
    bytes->bytes = {0xDE, 0xAD, 0xBE, 0xEF};

    amf3::Value root = amf3::Value::make(amf3::Type::Array);
    root.associative.emplace_back("nested", nestedArray);
    root.dense.push_back(intValue(1));
    auto doubleNode = std::make_shared<amf3::Value>();
    doubleNode->type = amf3::Type::Double;
    doubleNode->number = 2.5;
    root.dense.push_back(doubleNode);
    root.dense.push_back(stringValue("hello"));
    root.dense.push_back(sharedPoint);
    root.dense.push_back(sharedPoint);  // Compliant shared reference.
    root.dense.push_back(doubles);
    root.dense.push_back(dictionary);
    root.dense.push_back(bytes);
    return root;
}

}  // namespace

TEST_CASE(RoundTrip_Streaming_Rich_Tree_With_Shared_References) {
    const amf3::Value original = buildRichTree();
    const std::vector<std::uint8_t> encoded =
        amf3::encodeAmf3(original, amf3::Dialect::Streaming);
    CHECK(!encoded.empty());

    const amf3::Value decoded = amf3::parse(encoded);
    CHECK(amf3::deepEquals(original, decoded));

    // The shared Point is encoded once inline and referenced the second time.
    // Object table: root Array=0, nested Array=1, Point=2 -> ref header 0x04
    // preceded by the Streaming Object marker 0x0A.
    bool foundObjectRef = false;
    for (std::size_t i = 1; i + 1 < encoded.size(); ++i) {
        if (encoded[i - 1] == amf3::markers::STREAMING_OBJECT && encoded[i] == 0x04) {
            foundObjectRef = true;
        }
    }
    CHECK(foundObjectRef);

    // Decoded reuse preserves node identity (a sharing DAG, not a cycle).
    CHECK(decoded.dense.size() == 8u);
    CHECK(decoded.dense[3] == decoded.dense[4]);
    CHECK(decoded.dense[3]->className == std::string("Point"));
    CHECK_EQ(decoded.dense[3]->sealedMembers.size(), 2u);
    CHECK_EQ(decoded.dense[3]->dynamicMembers.size(), 1u);

    // Auto dialect also recovers the Streaming encoding.
    amf3::ParseOptions autoOptions;
    autoOptions.dialect = amf3::Dialect::Auto;
    const amf3::Value autoDecoded = amf3::parse(encoded, autoOptions);
    CHECK(amf3::deepEquals(original, autoDecoded));
}

TEST_CASE(RoundTrip_AdobeClassic_Rich_Tree) {
    const amf3::Value original = buildRichTree();
    const std::vector<std::uint8_t> encoded =
        amf3::encodeAmf3(original, amf3::Dialect::AdobeClassic);
    CHECK(!encoded.empty());

    amf3::ParseOptions options;
    options.dialect = amf3::Dialect::AdobeClassic;
    const amf3::Value decoded = amf3::parse(encoded, options);
    CHECK(amf3::deepEquals(original, decoded));
    CHECK(decoded.dense[3]->className == std::string("Point"));
    CHECK_EQ(decoded.dense[5]->vectorDouble.size(), 2u);
    CHECK(std::fabs(decoded.dense[5]->vectorDouble[0] - 1.5) < 1e-12);
}

TEST_CASE(Encoder_Emits_All_Marker_Types) {
    amf3::Encoder encoder(amf3::Dialect::Streaming);
    amf3::Value root = amf3::Value::make(amf3::Type::Array);
    root.dense.push_back(std::make_shared<amf3::Value>());  // Undefined
    auto nullNode = std::make_shared<amf3::Value>();
    nullNode->type = amf3::Type::Null;
    root.dense.push_back(nullNode);
    auto boolNode = std::make_shared<amf3::Value>();
    boolNode->type = amf3::Type::Boolean;
    boolNode->boolean = true;
    root.dense.push_back(boolNode);
    auto xmlNode = std::make_shared<amf3::Value>();
    xmlNode->type = amf3::Type::Xml;
    xmlNode->text = "<x/>";
    root.dense.push_back(xmlNode);
    const std::vector<std::uint8_t> bytes = encoder.encode(root);
    const amf3::Value decoded = amf3::parse(bytes);
    CHECK_EQ(decoded.dense.size(), 4u);
    CHECK(decoded.dense[0]->type == amf3::Type::Undefined);
    CHECK(decoded.dense[1]->type == amf3::Type::Null);
    CHECK(decoded.dense[2]->boolean);
    CHECK(decoded.dense[3]->type == amf3::Type::Xml);
    CHECK_EQ(decoded.dense[3]->text, std::string("<x/>"));
}

TEST_CASE(Hex_Decode_Helper) {
    Bytes out;
    CHECK(amf3::hexDecode("09 03 01", out));
    const Bytes expectedTriple{0x09, 0x03, 0x01};
    CHECK(out == expectedTriple);
    CHECK(amf3::hexDecode("0x00ff", out));
    const Bytes expectedPair{0x00, 0xFF};
    CHECK(out == expectedPair);
    CHECK(!amf3::hexDecode("abc", out));   // odd length
    CHECK(!amf3::hexDecode("zz", out));    // non-hex
    CHECK(amf3::hexDecode("", out));
    CHECK(out.empty());
}

TEST_CASE(Dump_Rendering_Contains_Structure) {
    const amf3::Value value = parseHex("060b68656c6c6f");
    const std::string rendered = amf3::dumpValue(value);
    CHECK(rendered.find("String(") != std::string::npos);
    CHECK(rendered.find("hello") != std::string::npos);

    const amf3::Value cloned = *amf3::cloneTree(value);
    CHECK(amf3::deepEquals(value, cloned));
}
