#include "amf_encoder.hpp"

#include "amf3/audit.hpp"
#include "amf3/c_api.h"
#include "amf3/json.hpp"

#include <bit>
#include <chrono>
#include <cstring>
#include <iostream>
#include <random>

using namespace amf3;
using namespace amf3_test;

namespace {

std::vector<std::vector<std::uint8_t>> split_chunks(const std::vector<std::uint8_t>& data,
                                                    std::size_t chunk_size) {
  std::vector<std::vector<std::uint8_t>> chunks;
  for (std::size_t offset = 0; offset < data.size(); offset += chunk_size) {
    const std::size_t length = std::min(chunk_size, data.size() - offset);
    chunks.emplace_back(data.begin() + static_cast<long>(offset),
                        data.begin() + static_cast<long>(offset + length));
  }
  return chunks;
}

class CountingVisitor : public Visitor {
public:
  std::uint64_t begin_length = 0;
  std::uint64_t chunk_count = 0;
  std::uint64_t total = 0;
  Fnv1a64 hash;
  void byte_array_begin(std::uint64_t length, std::uint32_t, EventMeta) override {
    begin_length = length;
  }
  void byte_array_chunk(std::span<const std::uint8_t> chunk) override {
    ++chunk_count;
    total += chunk.size();
    hash.update(chunk);
  }
};

class RecordingExternalizable : public ExternalizableHandler {
public:
  std::size_t consumed = 0;
  void read_external(Cursor& cursor, std::string_view) override {
    std::uint8_t scratch[4] = {0, 0, 0, 0};
    cursor.read_exact(scratch);
    consumed += 4;
  }
};

/// Chain of objects each with one sealed member "c" leading to a null leaf.
void emit_member_chain(AmfEncoder& encoder, int depth,
                       std::vector<std::uint64_t>* markers) {
  if (markers != nullptr) markers->push_back(encoder.bytes().size());
  encoder.object_header(1, false, false);
  encoder.object_class("");
  encoder.object_member_name("c");
  if (depth == 1) {
    encoder.null_value();
  } else {
    emit_member_chain(encoder, depth - 1, markers);
  }
}

}  // namespace

AMF3_TEST_CASE(empty_stream_empty_string_and_truncation_are_distinct) {
  DecodeResult empty = decode_buffer(std::span<const std::uint8_t>{});
  AMF3_CHECK(!empty.ok());
  AMF3_CHECK(empty.error.has_value());
  AMF3_CHECK(empty.error->code == ErrorCode::EmptyStream);
  AMF3_CHECK_EQ(empty.error->offset, 0ull);
  AMF3_CHECK_EQ(empty.messages.size(), 0u);

  DecodeResult empty_chunks = decode_chunks(std::vector<std::vector<std::uint8_t>>{});
  AMF3_CHECK(empty_chunks.error &&
             empty_chunks.error->code == ErrorCode::EmptyStream);

  // Empty string is a valid two-byte message: marker 0x06 + inline length 0.
  AmfEncoder encoder;
  encoder.marker(Marker::String);
  encoder.string_inline("");
  AMF3_CHECK_EQ(encoder.bytes().size(), 2u);
  AMF3_CHECK(encoder.bytes()[0] == 0x06 && encoder.bytes()[1] == 0x01);
  DecodeResult empty_string = decode_buffer(encoder.bytes());
  AMF3_CHECK(empty_string.ok());
  AMF3_CHECK_EQ(empty_string.messages.size(), 1u);
  AMF3_CHECK(empty_string.messages[0].root.type() == ValueType::String);
  AMF3_CHECK(empty_string.messages[0].root.as_string().empty());

  // Null is a one-byte message, not an empty stream.
  AmfEncoder null_encoder;
  null_encoder.null_value();
  DecodeResult null_result = decode_buffer(null_encoder.bytes());
  AMF3_CHECK(null_result.ok());
  AMF3_CHECK(null_result.messages[0].root.type() == ValueType::Null);

  // Truncated integer marker payload.
  const std::uint8_t truncated_int[] = {0x04};
  DecodeResult ti = decode_buffer(truncated_int);
  AMF3_CHECK(ti.error && ti.error->code == ErrorCode::TruncatedMessage);
  AMF3_CHECK_EQ(ti.error->offset, 1ull);

  // Truncated string payload: header declares one byte that is absent.
  const std::uint8_t truncated_string[] = {0x06, 0x03};
  DecodeResult ts = decode_buffer(truncated_string);
  AMF3_CHECK(ts.error && ts.error->code == ErrorCode::TruncatedMessage);
  AMF3_CHECK_EQ(ts.error->offset, 2ull);
}

AMF3_TEST_CASE(u29_signed_edges_and_canonical_wire) {
  struct Edge {
    std::int32_t signed_value;
    std::uint32_t raw;
    std::vector<std::uint8_t> wire;
  };
  const Edge edges[] = {
      {0, 0, {0x04, 0x00}},
      {127, 127, {0x04, 0x7f}},
      {128, 128, {0x04, 0x81, 0x00}},
      {16383, 16383, {0x04, 0xff, 0x7f}},
      {16384, 16384, {0x04, 0x81, 0x80, 0x00}},
      {2097151, 2097151, {0x04, 0xff, 0xff, 0x7f}},
      {2097152, 2097152, {0x04, 0x80, 0xc0, 0x80, 0x00}},
      {268435455, 268435455, {0x04, 0xbf, 0xff, 0xff, 0xff}},
      {-268435456, 0x10000000u, {0x04, 0xc0, 0x80, 0x80, 0x00}},
      {-1, 0x1fffffffu, {0x04, 0xff, 0xff, 0xff, 0xff}},
  };
  for (const Edge& edge : edges) {
    AmfEncoder encoder;
    encoder.integer_signed(edge.signed_value);
    AMF3_CHECK(encoder.bytes() == edge.wire);
    DecodeResult result = decode_buffer(encoder.bytes());
    AMF3_CHECK(result.ok());
    const IntegerData& integer = result.messages[0].root.as_integer();
    AMF3_CHECK_EQ(integer.signed_value, edge.signed_value);
    AMF3_CHECK_EQ(integer.u29, edge.raw);
    AMF3_CHECK_EQ(sign_extend_i29(edge.raw), edge.signed_value);
  }

  // A direct raw U29 maximum must decode to signed -1.
  const std::uint8_t raw_max[] = {0x04, 0xff, 0xff, 0xff, 0xff};
  DecodeResult result = decode_buffer(raw_max);
  AMF3_CHECK(result.ok());
  AMF3_CHECK_EQ(result.messages[0].root.as_integer().signed_value, -1);
}

AMF3_TEST_CASE(scalars_double_date_bool) {
  AmfEncoder encoder;
  encoder.bool_value(true);
  encoder.bool_value(false);
  encoder.double_value(3.14159265358979323846);
  encoder.double_value(-0.0);
  encoder.double_value(std::numeric_limits<double>::infinity());
  encoder.date(1700000000123.5);
  // Concatenate messages by encoding into one stream.
  DecodeResult result = decode_buffer(encoder.bytes());
  AMF3_CHECK(result.ok());
  AMF3_CHECK_EQ(result.messages.size(), 6u);
  AMF3_CHECK(result.messages[0].root.as_bool());
  AMF3_CHECK(!result.messages[1].root.as_bool());
  const double pi = result.messages[2].root.as_double();
  AMF3_CHECK_EQ(std::bit_cast<std::uint64_t>(pi),
                std::bit_cast<std::uint64_t>(3.14159265358979323846));
  AMF3_CHECK_EQ(std::bit_cast<std::uint64_t>(result.messages[3].root.as_double()),
                0x8000000000000000ull);
  AMF3_CHECK(std::isinf(result.messages[4].root.as_double()));
  AMF3_CHECK(result.messages[5].root.type() == ValueType::Date);
}

AMF3_TEST_CASE(date_decodes_big_endian_millis) {
  AmfEncoder encoder;
  encoder.date(0.0);
  encoder.date(1700000000123.5);
  DecodeResult result = decode_buffer(encoder.bytes());
  AMF3_CHECK(result.ok());
  AMF3_CHECK_EQ(result.messages.size(), 2u);
  AMF3_CHECK(result.messages[0].root.type() == ValueType::Date);
  AMF3_CHECK_EQ(result.messages[0].root.as_date_millis(), 0.0);
  AMF3_CHECK_EQ(result.messages[1].root.as_date_millis(), 1700000000123.5);
}

AMF3_TEST_CASE(utf8_valid_and_precise_invalid_offsets) {
  AmfEncoder good;
  good.marker(Marker::String);
  good.string_inline("hello");
  good.marker(Marker::String);
  good.string_inline("emoji-😀-café☃");
  DecodeResult ok_result = decode_buffer(good.bytes());
  AMF3_CHECK(ok_result.ok());
  AMF3_CHECK_EQ(ok_result.messages[1].root.as_string(),
               std::string("emoji-😀-café☃"));

  struct BadCase {
    std::vector<std::uint8_t> bytes;
    std::uint64_t bad_offset;
  };
  const BadCase bad[] = {
      {{0x06, 0x05, 0xFF, 0xFE}, 2},          // illegal lead byte
      {{0x06, 0x05, 0xE2, 0x82}, 2},          // truncated 3-byte sequence
      {{0x06, 0x07, 0xED, 0xA0, 0x80}, 2},   // UTF-16 surrogate U+D800
      {{0x06, 0x05, 0xC0, 0xAF}, 2},          // overlong '/'
      {{0x06, 0x09, 0xF4, 0x90, 0x80, 0x80}, 2}, // U+110000 out of range
  };
  for (const BadCase& bad_case : bad) {
    DecodeResult result = decode_buffer(bad_case.bytes);
    AMF3_CHECK(!result.ok());
    AMF3_CHECK(result.error->code == ErrorCode::InvalidUtf8);
    AMF3_CHECK_EQ(result.error->offset, bad_case.bad_offset);
  }

  // Invalid UTF-8 inside an object class name is reported at the same precision.
  AmfEncoder encoder;
  encoder.object_header(0, false, false);
  encoder.object_class(std::string("\xFF\xFE", 2));
  DecodeResult result = decode_buffer(encoder.bytes());
  AMF3_CHECK(result.error && result.error->code == ErrorCode::InvalidUtf8);
  AMF3_CHECK_EQ(result.error->offset, 3ull);  // 0A marker + 2B header + 0? header byte
}

AMF3_TEST_CASE(byte_array_streams_and_references_share_identity) {
  const std::size_t payload_size = 200000;
  std::vector<std::uint8_t> payload(payload_size);
  for (std::size_t i = 0; i < payload_size; ++i) payload[i] = static_cast<std::uint8_t>(i * 31 + 7);

  AmfEncoder encoder;
  encoder.byte_array_inline(payload);
  DecodeResult dom = decode_buffer(encoder.bytes());
  AMF3_CHECK(dom.ok());
  AMF3_CHECK(dom.messages[0].root.as_byte_array().bytes == payload);

  // Event streaming over 4096-byte chunks: no materialization in the visitor.
  std::vector<std::vector<std::uint8_t>> chunks = split_chunks(encoder.bytes(), 4096);
  CountingVisitor visitor;
  ChunkVectorSource source(chunks);
  StreamOutcome outcome = decode_source(source, visitor);
  AMF3_CHECK(outcome.ok);
  AMF3_CHECK_EQ(visitor.begin_length, payload_size);
  AMF3_CHECK_EQ(visitor.total, payload_size);
  AMF3_CHECK(visitor.chunk_count > 1);
  Fnv1a64 expected_hash;
  expected_hash.update(payload);
  AMF3_CHECK_EQ(visitor.hash.value(), expected_hash.value());

  // Object with two sealed byte arrays: inline then object-table reference.
  AmfEncoder ref_encoder;
  ref_encoder.object_header(2, false, false);
  ref_encoder.object_class("");
  ref_encoder.object_member_name("a");
  ref_encoder.object_member_name("b");
  ref_encoder.byte_array_inline(std::span<const std::uint8_t>(payload.data(), 16));
  ref_encoder.byte_array_ref(1);  // object#0 is the object, byte array is #1
  DecodeResult ref_result = decode_buffer(ref_encoder.bytes());
  AMF3_CHECK(ref_result.ok());
  const ObjectData& object = ref_result.messages[0].root.as_object();
  AMF3_CHECK_EQ(object.sealed_values.size(), 2u);
  AMF3_CHECK(object.sealed_values[0].type() == ValueType::ByteArray);
  AMF3_CHECK(object.sealed_values[1].type() == ValueType::ByteArray);
  AMF3_CHECK(object.sealed_values[1].node() == object.sealed_values[0].node());
}

AMF3_TEST_CASE(sparse_and_dense_arrays_with_string_refs) {
  AmfEncoder encoder;
  encoder.array_begin(2);                 // two dense values follow
  encoder.array_key("k");                 // string table index 0
  encoder.marker(Marker::Integer);
  encoder.u29(7);
  encoder.array_key_ref(0);               // reference the previous key string
  encoder.marker(Marker::String);
  encoder.string_inline("v");
  encoder.array_end_sparse();             // empty key terminator
  encoder.integer_signed(1);
  encoder.integer_signed(2);

  DecodeResult result = decode_buffer(encoder.bytes());
  AMF3_CHECK(result.ok());
  const ArrayData& array = result.messages[0].root.as_array();
  AMF3_CHECK_EQ(array.dense_count_declared, 2u);
  AMF3_CHECK_EQ(array.sparse.size(), 2u);
  AMF3_CHECK_EQ(array.sparse[0].key, std::string("k"));
  AMF3_CHECK(array.sparse[0].value.as_integer().signed_value == 7);
  AMF3_CHECK_EQ(array.sparse[1].key, std::string("k"));
  AMF3_CHECK_EQ(array.sparse[1].value.as_string(), std::string("v"));
  AMF3_CHECK_EQ(array.dense.size(), 2u);
  AMF3_CHECK(array.dense[0].as_integer().signed_value == 1);
  AMF3_CHECK(array.dense[1].as_integer().signed_value == 2);

  // Array reference inside an object preserves identity.
  AmfEncoder wrapper;
  wrapper.object_header(2, false, false);
  wrapper.object_class("");
  wrapper.object_member_name("arr");
  wrapper.object_member_name("arrref");
  wrapper.array_begin(0);
  wrapper.array_end_sparse();
  wrapper.array_ref(1);  // wrapper object is #0, array is #1
  DecodeResult wr = decode_buffer(wrapper.bytes());
  AMF3_CHECK(wr.ok());
  const ObjectData& obj = wr.messages[0].root.as_object();
  AMF3_CHECK(obj.sealed_values[0].type() == ValueType::Array);
  AMF3_CHECK(obj.sealed_values[1].type() == ValueType::Array);
  AMF3_CHECK(obj.sealed_values[1].node() == obj.sealed_values[0].node());
}

AMF3_TEST_CASE(object_traits_dynamic_sealed_and_trait_reference) {
  AmfEncoder encoder;
  encoder.object_header(2, true, false);
  encoder.object_class("com.example.Point");
  encoder.object_member_name("x");
  encoder.object_member_name("y");
  encoder.integer_signed(10);
  encoder.integer_signed(20);
  encoder.string_inline("z");
  encoder.bool_value(true);
  encoder.object_dynamic_end();

  DecodeResult result = decode_buffer(encoder.bytes());
  AMF3_CHECK(result.ok());
  const ObjectData& object = result.messages[0].root.as_object();
  AMF3_CHECK_EQ(object.class_name, std::string("com.example.Point"));
  AMF3_CHECK(object.dynamic);
  AMF3_CHECK(!object.externalizable);
  AMF3_CHECK_EQ(object.trait_index, 0u);
  AMF3_CHECK_EQ(object.sealed_names.size(), 2u);
  AMF3_CHECK_EQ(object.sealed_names[0], std::string("x"));
  AMF3_CHECK_EQ(object.sealed_names[1], std::string("y"));
  AMF3_CHECK_EQ(object.sealed_values[0].as_integer().signed_value, 10);
  AMF3_CHECK_EQ(object.sealed_values[1].as_integer().signed_value, 20);
  AMF3_CHECK_EQ(object.dynamic_properties.size(), 1u);
  AMF3_CHECK_EQ(object.dynamic_properties[0].first, std::string("z"));
  AMF3_CHECK(object.dynamic_properties[0].second.as_bool());

  // Two array elements: first defines traits #0, second references them.
  AmfEncoder pair;
  pair.array_begin(2);
  pair.array_end_sparse();
  pair.object_header(2, true, false);
  pair.object_class("com.example.Point");
  pair.object_member_name("x");
  pair.object_member_name("y");
  pair.integer_signed(11);
  pair.integer_signed(22);
  pair.string_inline("z");
  pair.bool_value(false);
  pair.object_dynamic_end();
  pair.object_header(0, false, false, true, 0);  // trait reference #0
  pair.integer_signed(33);
  pair.integer_signed(44);
  pair.string_inline("z");
  pair.bool_value(true);
  pair.object_dynamic_end();
  DecodeResult pair_result = decode_buffer(pair.bytes());
  AMF3_CHECK(pair_result.ok());
  const ArrayData& pair_array = pair_result.messages[0].root.as_array();
  AMF3_CHECK_EQ(pair_array.dense.size(), 2u);
  const ObjectData& second = pair_array.dense[1].as_object();
  AMF3_CHECK_EQ(second.class_name, std::string("com.example.Point"));
  AMF3_CHECK_EQ(second.sealed_names.size(), 2u);
  AMF3_CHECK_EQ(second.sealed_values[0].as_integer().signed_value, 33);
  AMF3_CHECK_EQ(second.dynamic_properties[0].second.as_bool(), true);

  // Trait reference out of range reports the header offset precisely.
  const std::uint8_t bad_trait[] = {0x0a, 0x15};  // trait ref index 5
  DecodeResult bad = decode_buffer(bad_trait);
  AMF3_CHECK(bad.error && bad.error->code == ErrorCode::ReferenceOutOfRange);
  AMF3_CHECK_EQ(bad.error->offset, 1ull);
  AMF3_CHECK(bad.error->table == TableId::Traits);
  AMF3_CHECK_EQ(bad.error->index, 5u);
}

AMF3_TEST_CASE(externalizable_objects_are_intercepted_or_handled) {
  AmfEncoder encoder;
  encoder.object_header(0, false, true);  // externalizable, no sealed members
  encoder.object_class("com.secret.Ext");
  encoder.append_bytes({0xde, 0xad, 0xbe, 0xef});

  Options default_options;
  DecodeResult blocked = decode_buffer(encoder.bytes(), default_options);
  AMF3_CHECK(!blocked.ok());
  AMF3_CHECK(blocked.error->code == ErrorCode::ExternalizableUndeclared);
  AMF3_CHECK_EQ(blocked.error->offset, 0ull);
  AMF3_CHECK(blocked.error->class_name == "com.secret.Ext");

  // Declared handler consumes the custom payload; a following message decodes.
  Options handled_options;
  auto handler = std::make_shared<RecordingExternalizable>();
  handled_options.externalizable["com.secret.Ext"] = handler;
  AmfEncoder with_followup = encoder;  // copy bytes
  with_followup.null_value();
  DecodeResult handled = decode_buffer(with_followup.bytes(), handled_options);
  AMF3_CHECK(handled.ok());
  AMF3_CHECK_EQ(handler->consumed, 4u);
  AMF3_CHECK_EQ(handled.messages.size(), 2u);
  AMF3_CHECK(handled.messages[1].root.type() == ValueType::Null);

  // A handler registered for another class does not authorize this one.
  Options other_options;
  other_options.externalizable["com.other.Ext"] =
      std::make_shared<RecordingExternalizable>();
  DecodeResult still_blocked = decode_buffer(encoder.bytes(), other_options);
  AMF3_CHECK(still_blocked.error &&
             still_blocked.error->code == ErrorCode::ExternalizableUndeclared);
}

AMF3_TEST_CASE(typed_vectors_all_four_kinds) {
  AmfEncoder ints;
  ints.vector_int_begin(4, true);
  ints.vector_int_element(1);
  ints.vector_int_element(-1);
  ints.vector_int_element(0);
  ints.vector_int_element(2147483647);
  DecodeResult ir = decode_buffer(ints.bytes());
  AMF3_CHECK(ir.ok());
  const VectorData& iv = ir.messages[0].root.as_vector();
  AMF3_CHECK(iv.marker == Marker::VectorInt);
  AMF3_CHECK(iv.fixed);
  AMF3_CHECK_EQ(iv.int_values, (std::vector<std::int32_t>{1, -1, 0, 2147483647}));

  AmfEncoder uints;
  uints.vector_uint_begin(3, false);
  uints.vector_uint_element(0);
  uints.vector_uint_element(1);
  uints.vector_uint_element(4294967295u);
  DecodeResult ur = decode_buffer(uints.bytes());
  AMF3_CHECK(ur.ok());
  AMF3_CHECK_EQ(ur.messages[0].root.as_vector().uint_values,
                (std::vector<std::uint32_t>{0, 1, 4294967295u}));

  AmfEncoder doubles;
  doubles.vector_double_begin(3);
  doubles.be64(1.5);
  doubles.be64(-2.25);
  doubles.be64(0.0);
  DecodeResult dr = decode_buffer(doubles.bytes());
  AMF3_CHECK(dr.ok());
  const auto& dv = dr.messages[0].root.as_vector().double_values;
  AMF3_CHECK_EQ(dv.size(), 3u);
  AMF3_CHECK(dv[0] == 1.5 && dv[1] == -2.25 && dv[2] == 0.0);

  AmfEncoder objects;
  objects.vector_object_begin(2, "com.example.Item");
  objects.null_value();
  objects.integer_signed(5);
  DecodeResult orr = decode_buffer(objects.bytes());
  AMF3_CHECK(orr.ok());
  const VectorData& ov = orr.messages[0].root.as_vector();
  AMF3_CHECK_EQ(ov.type_name, std::string("com.example.Item"));
  AMF3_CHECK_EQ(ov.object_values.size(), 2u);
  AMF3_CHECK(ov.object_values[0].type() == ValueType::Null);
  AMF3_CHECK(ov.object_values[1].as_integer().signed_value == 5);

  const std::uint8_t bad_vector_ref[] = {0x0d, 0x00};
  DecodeResult vr = decode_buffer(bad_vector_ref);
  AMF3_CHECK(vr.error && vr.error->code == ErrorCode::ReferenceOutOfRange);
  AMF3_CHECK_EQ(vr.error->offset, 1ull);
}

AMF3_TEST_CASE(dictionary_count_weak_keys_and_arbitrary_keys) {
  AmfEncoder encoder;
  encoder.dictionary_begin(2, true);
  encoder.marker(Marker::String);
  encoder.string_inline("a");
  encoder.integer_signed(1);
  encoder.bool_value(true);  // key: boolean true
  encoder.marker(Marker::String);
  encoder.string_inline("yes");  // value
  DecodeResult result = decode_buffer(encoder.bytes());
  AMF3_CHECK(result.ok());
  const DictionaryData& dict = result.messages[0].root.as_dictionary();
  AMF3_CHECK(dict.weak_keys);
  AMF3_CHECK_EQ(dict.entries.size(), 2u);
  AMF3_CHECK_EQ(dict.entries[0].key.as_string(), std::string("a"));
  AMF3_CHECK(dict.entries[0].value.as_integer().signed_value == 1);
  AMF3_CHECK(dict.entries[1].key.type() == ValueType::Bool);
  AMF3_CHECK(dict.entries[1].key.as_bool());
  AMF3_CHECK_EQ(dict.entries[1].value.as_string(), std::string("yes"));

  const std::uint8_t bad_dict_ref[] = {0x11, 0x00};
  DecodeResult bad = decode_buffer(bad_dict_ref);
  AMF3_CHECK(bad.error && bad.error->code == ErrorCode::ReferenceOutOfRange);
  AMF3_CHECK_EQ(bad.error->offset, 1ull);
}

AMF3_TEST_CASE(nesting_limit_128_allowed_129_rejected_with_offset) {
  std::vector<std::uint64_t> markers;

  AmfEncoder ok_chain;
  emit_member_chain(ok_chain, 128, nullptr);
  DecodeResult ok_result = decode_buffer(ok_chain.bytes());
  AMF3_CHECK(ok_result.ok());
  Value cursor = ok_result.messages[0].root;
  for (int level = 0; level < 128; ++level) {
    AMF3_CHECK(cursor.type() == ValueType::Object);
    cursor = cursor.as_object().sealed_values[0];
  }
  AMF3_CHECK(cursor.type() == ValueType::Null);

  markers.clear();
  AmfEncoder deep_chain;
  emit_member_chain(deep_chain, 129, &markers);
  DecodeResult deep_result = decode_buffer(deep_chain.bytes());
  AMF3_CHECK(!deep_result.ok());
  AMF3_CHECK(deep_result.error->code == ErrorCode::NestingLimitExceeded);
  AMF3_CHECK_EQ(deep_result.error->offset, markers[128]);
  AMF3_CHECK(deep_chain.bytes()[markers[128]] ==
             static_cast<std::uint8_t>(Marker::Object));

  Options tight;
  tight.max_nesting_depth = 3;
  AmfEncoder chain4;
  std::vector<std::uint64_t> markers4;
  emit_member_chain(chain4, 4, &markers4);
  DecodeResult tight_result = decode_buffer(chain4.bytes(), tight);
  AMF3_CHECK(tight_result.error &&
             tight_result.error->code == ErrorCode::NestingLimitExceeded);
  AMF3_CHECK_EQ(tight_result.error->offset, markers4[3]);
}

AMF3_TEST_CASE(illegal_marker_reports_exact_offset) {
  const std::uint8_t bad[] = {0xFF};
  DecodeResult result = decode_buffer(bad);
  AMF3_CHECK(result.error->code == ErrorCode::IllegalMarker);
  AMF3_CHECK_EQ(result.error->offset, 0ull);
  AMF3_CHECK_EQ(result.error->marker, 0xFFu);

  AmfEncoder stream;
  stream.null_value();          // offset 0
  stream.append_bytes({0xFE});  // offset 1
  stream.integer_signed(9);     // offsets 2..3
  DecodeResult multi = decode_buffer(stream.bytes());
  AMF3_CHECK_EQ(multi.messages.size(), 1u);
  AMF3_CHECK(multi.error->code == ErrorCode::IllegalMarker);
  AMF3_CHECK_EQ(multi.error->offset, 1ull);
}

AMF3_TEST_CASE(reference_tables_reset_per_top_level_message) {
  AmfEncoder stream;
  stream.marker(Marker::String);
  stream.string_inline("alpha");  // message 0, string table index 0
  stream.marker(Marker::String);
  stream.string_ref(0);           // message 1 references index 0 of a fresh table
  DecodeResult result = decode_buffer(stream.bytes());
  AMF3_CHECK_EQ(result.messages.size(), 1u);
  AMF3_CHECK(result.error->code == ErrorCode::ReferenceOutOfRange);
  // First message: 06 0b + 5 bytes = 7 bytes; second marker at 7; ref header at 8.
  AMF3_CHECK_EQ(result.error->offset, 8ull);
  AMF3_CHECK(result.error->table == TableId::String);

  // Re-defining the same string in the next independent message is legal.
  AmfEncoder independent;
  independent.marker(Marker::String);
  independent.string_inline("alpha");
  independent.marker(Marker::String);
  independent.string_inline("alpha");
  DecodeResult ok = decode_buffer(independent.bytes());
  AMF3_CHECK(ok.ok());
  AMF3_CHECK_EQ(ok.messages.size(), 2u);

  // Object table reset as well.
  AmfEncoder objects;
  objects.byte_array_inline(std::vector<std::uint8_t>{1, 2, 3});
  objects.marker(Marker::ByteArray);
  objects.u29(0);  // object reference index 0 in fresh table
  DecodeResult obj_result = decode_buffer(objects.bytes());
  AMF3_CHECK_EQ(obj_result.messages.size(), 1u);
  AMF3_CHECK(obj_result.error->code == ErrorCode::ReferenceOutOfRange);
  AMF3_CHECK(obj_result.error->table == TableId::Object);
}

AMF3_TEST_CASE(c_abi_json_entry_point) {
  AMF3_CHECK(std::string(amf3_version()) == "1.0.0");
  const std::uint8_t input[] = {0x06, 0x05, 'h', 'i'};  // "hi"
  char* json = nullptr;
  char* error = nullptr;
  const int rc = amf3_decode_json(input, sizeof(input), 0, &json, &error);
  AMF3_CHECK_EQ(rc, 0);
  AMF3_CHECK(json != nullptr);
  AMF3_CHECK(std::string(json).find("\"type\":\"string\"") != std::string::npos);
  AMF3_CHECK(std::string(json).find("hi") != std::string::npos);
  amf3_free_string(json);
  amf3_free_string(error);

  const std::uint8_t bad[] = {0xFF};
  char* bad_json = nullptr;
  char* bad_error = nullptr;
  const int bad_rc = amf3_decode_json(bad, sizeof(bad), 0, &bad_json, &bad_error);
  AMF3_CHECK_EQ(bad_rc, 1);
  AMF3_CHECK(bad_error != nullptr);
  AMF3_CHECK(std::string(bad_error).find("IllegalMarker") != std::string::npos);
  AMF3_CHECK(bad_json != nullptr);  // JSON with empty messages still produced
  amf3_free_string(bad_json);
  amf3_free_string(bad_error);
}

int main() {
  int failures = 0;
  std::size_t executed = 0;
  for (const TestCase& test_case : test_registry()) {
    ++executed;
    try {
      test_case.function();
      std::cout << "[PASS] " << test_case.name << '\n';
    } catch (const std::exception& error) {
      ++failures;
      std::cerr << "[FAIL] " << test_case.name << ": " << error.what() << '\n';
    }
  }
  std::cout << executed << " test cases, " << failures << " failure(s)\n";
  return failures == 0 ? 0 : 1;
}
