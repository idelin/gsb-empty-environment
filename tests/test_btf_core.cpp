#include "btf_builder.hpp"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

namespace core = btfcore;
using btf_test::BtfBuilder;
using btf_test::EnumSpec;
using btf_test::MemberSpec;

namespace {

int g_failures = 0;

void check(bool condition, const char* expression, const char* file, int line) {
  if (!condition) {
    std::fprintf(stderr, "FAIL %s:%d: %s\n", file, line, expression);
    ++g_failures;
  }
}

#define CHECK(cond) check((cond), #cond, __FILE__, __LINE__)

void put_le32(std::vector<uint8_t>& buffer, size_t offset, uint32_t value) {
  buffer[offset] = static_cast<uint8_t>(value & 0xFFu);
  buffer[offset + 1] = static_cast<uint8_t>((value >> 8u) & 0xFFu);
  buffer[offset + 2] = static_cast<uint8_t>((value >> 16u) & 0xFFu);
  buffer[offset + 3] = static_cast<uint8_t>((value >> 24u) & 0xFFu);
}

uint64_t make_insn(uint8_t code, int16_t off, int32_t imm) {
  core::BpfInsn insn;
  insn.code = code;
  insn.dst_src = 0;
  insn.off = off;
  insn.imm = imm;
  return core::store_bpf_insn(insn);
}

void test_parse_kinds() {
  BtfBuilder builder;
  const uint32_t i32 = builder.add_int("int", 4, true);
  const uint32_t u32 = builder.add_int("unsigned int", 4, false);
  const uint32_t arr = builder.add_array("", i32, u32, 4);
  const uint32_t fwd = builder.add_fwd("opaque", false);
  const uint32_t td = builder.add_typedef("myint", i32);
  const uint32_t cst = builder.add_const("", i32);
  const uint32_t vol = builder.add_volatile("", i32);
  const uint32_t rst = builder.add_restrict("", i32);
  const uint32_t en = builder.add_enum("E", 4, {{"A", -1}, {"B", 2}});
  const uint32_t e64 = builder.add_enum64("E64", 8, {{"BIG", 0x123456789LL}});
  const uint32_t st = builder.add_struct(
      "S", 16, {{"a", i32, 0, 0}, {"b", u32, 32, 4}});
  const uint32_t un = builder.add_union("U", 4, {{"x", i32, 0, 0}});
  const std::vector<uint8_t> bytes = builder.build();

  core::Btf btf(bytes.data(), bytes.size());
  CHECK(btf.valid());
  CHECK(btf.error().empty());
  CHECK(btf.order() == core::ByteOrder::Little);
  CHECK(btf.type_count() == 12u);

  core::TypeView view;
  CHECK(btf.type(i32, view));
  CHECK(view.kind == core::BtfKind::Int);
  CHECK(view.name == "int");
  CHECK(view.size == 4u);
  core::IntView int_view;
  CHECK(btf.int_info(view, int_view));
  CHECK(int_view.is_signed);
  CHECK(int_view.bits == 32u);

  CHECK(btf.type(u32, view));
  CHECK(btf.int_info(view, int_view));
  CHECK(!int_view.is_signed);

  CHECK(btf.type(arr, view));
  CHECK(view.kind == core::BtfKind::Array);
  core::ArrayView array_view;
  CHECK(btf.array_info(view, array_view));
  CHECK(array_view.elem_type == i32);
  CHECK(array_view.nelems == 4u);
  uint64_t size = 0;
  std::string err;
  CHECK(btf.resolve_size_bytes(arr, size, err));
  CHECK(size == 16u);

  CHECK(btf.type(fwd, view));
  CHECK(view.kind == core::BtfKind::Fwd);
  CHECK(view.name == "opaque");

  uint32_t resolved = 0;
  CHECK(btf.resolve_modifiers(td, resolved));
  CHECK(resolved == i32);
  CHECK(btf.resolve_modifiers(cst, resolved));
  CHECK(resolved == i32);
  CHECK(btf.resolve_modifiers(vol, resolved));
  CHECK(resolved == i32);
  CHECK(btf.resolve_modifiers(rst, resolved));
  CHECK(resolved == i32);

  CHECK(btf.type(st, view));
  CHECK(view.kind == core::BtfKind::Struct);
  CHECK(view.kind_flag);
  CHECK(view.vlen == 2u);
  core::MemberView member;
  CHECK(btf.member(view, 0, member));
  CHECK(member.name == "a");
  CHECK(member.bit_offset == 0u);
  CHECK(member.bitfield_size == 0u);
  CHECK(!member.is_bitfield);
  CHECK(btf.member(view, 1, member));
  CHECK(member.name == "b");
  CHECK(member.bit_offset == 32u);
  CHECK(member.bitfield_size == 4u);
  CHECK(member.is_bitfield);

  CHECK(btf.type(un, view));
  CHECK(view.kind == core::BtfKind::Union);
  CHECK(btf.member(view, 0, member));
  CHECK(member.name == "x");

  CHECK(btf.type(en, view));
  CHECK(view.kind == core::BtfKind::Enum);
  core::EnumValueView enum_value;
  CHECK(btf.enum_value(view, 0, enum_value));
  CHECK(enum_value.name == "A");
  CHECK(enum_value.value == -1);
  CHECK(btf.enum_value(view, 1, enum_value));
  CHECK(enum_value.value == 2);

  CHECK(btf.type(e64, view));
  CHECK(view.kind == core::BtfKind::Enum64);
  CHECK(btf.enum_value(view, 0, enum_value));
  CHECK(enum_value.value == 0x123456789LL);

  // Same type graph, big-endian encoding.
  BtfBuilder big(core::ByteOrder::Big);
  const uint32_t bi32 = big.add_int("int", 4, true);
  const uint32_t bu32 = big.add_int("unsigned int", 4, false);
  const uint32_t bst = big.add_struct(
      "S", 16, {{"a", bi32, 0, 0}, {"b", bu32, 32, 4}});
  const std::vector<uint8_t> big_bytes = big.build();
  core::Btf big_btf(big_bytes.data(), big_bytes.size());
  CHECK(big_btf.valid());
  CHECK(big_btf.order() == core::ByteOrder::Big);
  CHECK(big_btf.type_count() == 3u);
  CHECK(big_btf.type(bi32, view));
  CHECK(view.name == "int");
  CHECK(big_btf.int_info(view, int_view));
  CHECK(int_view.is_signed);
  CHECK(big_btf.type(bst, view));
  CHECK(view.kind == core::BtfKind::Struct);
  CHECK(big_btf.member(view, 1, member));
  CHECK(member.name == "b");
  CHECK(member.bit_offset == 32u);
  CHECK(member.bitfield_size == 4u);
}

void test_malformed_buffers() {
  core::Btf empty(nullptr, 0);
  CHECK(!empty.valid());

  BtfBuilder builder;
  const uint32_t i32 = builder.add_int("int", 4, true);
  (void)builder.add_struct("S", 8, {{"a", i32, 0, 0}});
  const std::vector<uint8_t> base = builder.build();

  {
    std::vector<uint8_t> bad = base;
    bad[0] = 0x00;
    core::Btf btf(bad.data(), bad.size());
    CHECK(!btf.valid());
    CHECK(!btf.error().empty());
  }
  {
    std::vector<uint8_t> bad = base;
    put_le32(bad, 4, 8);
    core::Btf btf(bad.data(), bad.size());
    CHECK(!btf.valid());
  }
  {
    std::vector<uint8_t> bad = base;
    put_le32(bad, 12, 11);
    core::Btf btf(bad.data(), bad.size());
    CHECK(!btf.valid());
  }
  {
    std::vector<uint8_t> bad = base;
    put_le32(bad, 20, 1);
    core::Btf btf(bad.data(), bad.size());
    CHECK(!btf.valid());
  }
  {
    std::vector<uint8_t> bad = base;
    put_le32(bad, 24, 0xFFFFu);
    core::Btf btf(bad.data(), bad.size());
    CHECK(!btf.valid());
  }
  {
    std::vector<uint8_t> bad = base;
    bad[24 + 7] = 0x7F;
    core::Btf btf(bad.data(), bad.size());
    CHECK(!btf.valid());
  }
  {
    std::vector<uint8_t> bad(base.begin(), base.end() - 2);
    core::Btf btf(bad.data(), bad.size());
    CHECK(!btf.valid());
  }
}

void test_accessor_parse() {
  core::CoreAccessor accessor;
  std::string err;
  CHECK(core::parse_core_accessor("0:2:1:0", accessor, err));
  CHECK(accessor.indices.size() == 4u);
  CHECK(accessor.indices[0] == 0u);
  CHECK(accessor.indices[1] == 2u);
  CHECK(accessor.indices[2] == 1u);
  CHECK(accessor.indices[3] == 0u);
  CHECK(core::parse_core_accessor("7", accessor, err));
  CHECK(accessor.indices.size() == 1u);
  CHECK(accessor.indices[0] == 7u);

  CHECK(!core::parse_core_accessor("", accessor, err));
  CHECK(!core::parse_core_accessor("0:", accessor, err));
  CHECK(!core::parse_core_accessor(":0", accessor, err));
  CHECK(!core::parse_core_accessor("1:x", accessor, err));
  CHECK(!core::parse_core_accessor("4294967296", accessor, err));
}

struct ReorderFixture {
  std::vector<uint8_t> local_bytes;
  std::vector<uint8_t> target_bytes;
  uint32_t local_root = 0;
  uint32_t target_root = 0;
};

ReorderFixture make_reorder_fixture() {
  ReorderFixture fixture;
  BtfBuilder local;
  const uint32_t li32 = local.add_int("int", 4, true);
  fixture.local_root = local.add_struct(
      "task", 16,
      {{"pid", li32, 0, 0}, {"state", li32, 32, 0}, {"flags", li32, 64, 0}});
  fixture.local_bytes = local.build();

  BtfBuilder target;
  const uint32_t ti32 = target.add_int("int", 4, true);
  fixture.target_root = target.add_struct(
      "task", 16,
      {{"flags", ti32, 0, 0}, {"state", ti32, 32, 0}, {"pid", ti32, 64, 0}});
  fixture.target_bytes = target.build();
  return fixture;
}

void test_field_reorder() {
  const ReorderFixture fixture = make_reorder_fixture();
  core::Btf local(fixture.local_bytes.data(), fixture.local_bytes.size());
  core::Btf target(fixture.target_bytes.data(), fixture.target_bytes.size());
  CHECK(local.valid());
  CHECK(target.valid());

  core::CoreReloResult result;
  CHECK(core::compute_relocation(local, target, fixture.local_root, "0:0",
                                 core::CoreReloKind::FieldByteOffset, result));
  CHECK(result.ok);
  CHECK(result.field_exists);
  CHECK(result.value == 8u);
  CHECK(result.local_bit_offset == 0u);
  CHECK(result.target_bit_offset == 64u);

  CHECK(core::compute_relocation(local, target, fixture.local_root, "0:0",
                                 core::CoreReloKind::FieldByteSize, result));
  CHECK(result.value == 4u);
  CHECK(result.byte_size == 4u);

  CHECK(core::compute_relocation(local, target, fixture.local_root, "0:0",
                                 core::CoreReloKind::FieldSigned, result));
  CHECK(result.value == 1u);
  CHECK(result.is_signed);

  BtfBuilder unsigned_target;
  const uint32_t tu32 = unsigned_target.add_int("unsigned int", 4, false);
  unsigned_target.add_struct(
      "task", 16,
      {{"flags", tu32, 0, 0}, {"state", tu32, 32, 0}, {"pid", tu32, 64, 0}});
  const std::vector<uint8_t> unsigned_bytes = unsigned_target.build();
  core::Btf unsigned_btf(unsigned_bytes.data(), unsigned_bytes.size());
  CHECK(core::compute_relocation(local, unsigned_btf, fixture.local_root, "0:0",
                                 core::CoreReloKind::FieldSigned, result));
  CHECK(result.value == 0u);
  CHECK(!result.is_signed);

  CHECK(core::compute_relocation(local, target, fixture.local_root, "0:0",
                                 core::CoreReloKind::FieldExists, result));
  CHECK(result.value == 1u);

  CHECK(core::compute_relocation(local, target, fixture.local_root, "0:2",
                                 core::CoreReloKind::FieldByteOffset, result));
  CHECK(result.value == 0u);

  // Leading root GEP index: s[2]->pid.
  CHECK(core::compute_relocation(local, target, fixture.local_root, "2:0",
                                 core::CoreReloKind::FieldByteOffset, result));
  CHECK(result.value == 40u);
  CHECK(result.local_bit_offset == 256u);
  CHECK(result.target_bit_offset == 320u);

  std::vector<uint64_t> words(2, 0u);
  words[0] = make_insn(0x61, 0, 0);
  CHECK(core::relocate_bpf_instruction(
      local, target, fixture.local_root, "0:0",
      core::CoreReloKind::FieldByteOffset, words.data(), words.size(), 0, result));
  const core::BpfInsn patched = core::load_bpf_insn(words[0]);
  CHECK(patched.code == 0x61u);
  CHECK(patched.off == 8);
}

void test_anonymous_union() {
  BtfBuilder local;
  const uint32_t li32 = local.add_int("int", 4, true);
  const uint32_t lu = local.add_union(
      "", 4, {{"x", li32, 0, 0}, {"y", li32, 0, 0}});
  const uint32_t lroot = local.add_struct("S", 4, {{"", lu, 0, 0}});
  const uint32_t ldirect = local.add_struct("SDirect", 4, {{"y", li32, 0, 0}});
  const std::vector<uint8_t> local_bytes = local.build();

  BtfBuilder target;
  const uint32_t tchar = target.add_int("char", 1, true);
  const uint32_t ti32 = target.add_int("int", 4, true);
  const uint32_t tlong = target.add_int("long int", 8, true);
  const uint32_t tarray = target.add_array("", tchar, ti32, 8);
  const uint32_t tu = target.add_union(
      "", 8, {{"z", tlong, 0, 0}, {"y", ti32, 0, 0}});
  const uint32_t troot = target.add_struct(
      "S", 16, {{"pad", tarray, 0, 0}, {"", tu, 64, 0}});
  const uint32_t ts = target.add_struct("SAnon", 16, {{"pad", tarray, 0, 0}});
  (void)ts;
  const uint32_t tsdirect = target.add_struct(
      "SDirect", 16, {{"pad", tarray, 0, 0}, {"", tu, 64, 0}});
  const std::vector<uint8_t> target_bytes = target.build();

  core::Btf local_btf(local_bytes.data(), local_bytes.size());
  core::Btf target_btf(target_bytes.data(), target_bytes.size());
  CHECK(local_btf.valid());
  CHECK(target_btf.valid());
  (void)troot;

  core::CoreReloResult result;
  CHECK(core::compute_relocation(local_btf, target_btf, lroot, "0:0:1",
                                 core::CoreReloKind::FieldByteOffset, result));
  CHECK(result.value == 8u);
  CHECK(result.target_bit_offset == 64u);

  // Source-level chains often omit anonymous union levels: index 1 addresses
  // the second field of the anonymous union directly.
  CHECK(core::compute_relocation(local_btf, target_btf, lroot, "0:1",
                                 core::CoreReloKind::FieldByteOffset, result));
  CHECK(result.value == 8u);

  CHECK(core::compute_relocation(local_btf, target_btf, ldirect, "0:0",
                                 core::CoreReloKind::FieldByteOffset, result));
  CHECK(result.value == 8u);
  CHECK(result.field_exists);
  CHECK(result.target_root_id == tsdirect);
}

void test_bitfields() {
  BtfBuilder local;
  const uint32_t lu32 = local.add_int("unsigned int", 4, false);
  const uint32_t lroot = local.add_struct(
      "B", 4, {{"a", lu32, 0, 3}, {"b", lu32, 3, 5}});
  const std::vector<uint8_t> local_bytes = local.build();

  BtfBuilder target;
  const uint32_t tu32 = target.add_int("unsigned int", 4, false);
  const uint32_t troot = target.add_struct(
      "B", 4, {{"pad", tu32, 0, 2}, {"b", tu32, 2, 6}, {"a", tu32, 8, 4}});
  const std::vector<uint8_t> target_bytes = target.build();

  core::Btf local_btf(local_bytes.data(), local_bytes.size());
  core::Btf target_btf(target_bytes.data(), target_bytes.size());
  CHECK(local_btf.valid());
  CHECK(target_btf.valid());
  (void)lroot;
  (void)troot;

  core::CoreReloResult result;
  CHECK(core::compute_relocation(local_btf, target_btf, lroot, "0:1",
                                 core::CoreReloKind::FieldLshiftU64, result));
  CHECK(result.value == 56u);
  CHECK(result.target_bit_offset == 2u);
  CHECK(result.field_bit_size == 6u);

  CHECK(core::compute_relocation(local_btf, target_btf, lroot, "0:1",
                                 core::CoreReloKind::FieldRshiftU64, result));
  CHECK(result.value == 58u);

  CHECK(core::compute_relocation(local_btf, target_btf, lroot, "0:0",
                                 core::CoreReloKind::FieldLshiftU64, result));
  CHECK(result.value == 60u);
  CHECK(result.target_bit_offset == 8u);
  CHECK(result.field_bit_size == 4u);
  CHECK(result.byte_size == 0u);

  CHECK(core::compute_relocation(local_btf, target_btf, lroot, "0:1",
                                 core::CoreReloKind::FieldSigned, result));
  CHECK(result.value == 0u);

  std::vector<uint64_t> words(1, 0u);
  words[0] = make_insn(0x67, 0, 0);
  CHECK(core::relocate_bpf_instruction(
      local_btf, target_btf, lroot, "0:1",
      core::CoreReloKind::FieldLshiftU64, words.data(), words.size(), 0, result));
  const core::BpfInsn patched = core::load_bpf_insn(words[0]);
  CHECK(patched.code == 0x67u);
  CHECK(patched.imm == 56);
}

void test_flavor_matching() {
  BtfBuilder local;
  const uint32_t li32 = local.add_int("int", 4, true);
  const uint32_t lroot = local.add_struct("foo", 4, {{"a", li32, 0, 0}});
  const std::vector<uint8_t> local_bytes = local.build();

  BtfBuilder target;
  const uint32_t ti32 = target.add_int("int", 4, true);
  const uint32_t exact = target.add_struct("foo", 4, {{"a", ti32, 0, 0}});
  const uint32_t flavored = target.add_struct(
      "foo___kernel_v2", 8, {{"pad", ti32, 0, 0}, {"a", ti32, 32, 0}});
  const std::vector<uint8_t> target_bytes = target.build();

  core::Btf local_btf(local_bytes.data(), local_bytes.size());
  core::Btf target_btf(target_bytes.data(), target_bytes.size());
  CHECK(local_btf.valid());
  CHECK(target_btf.valid());
  (void)exact;
  (void)flavored;

  // Exact type names win over flavor-stripped candidates.
  core::CoreReloResult result;
  CHECK(core::compute_relocation(local_btf, target_btf, lroot, "0:0",
                                 core::CoreReloKind::FieldByteOffset, result));
  CHECK(result.value == 0u);

  BtfBuilder only_flavor;
  const uint32_t fi32 = only_flavor.add_int("int", 4, true);
  only_flavor.add_struct("foo___kernel_v3", 8,
                         {{"pad", fi32, 0, 0}, {"a", fi32, 32, 0}});
  const std::vector<uint8_t> flavor_bytes = only_flavor.build();
  core::Btf flavor_btf(flavor_bytes.data(), flavor_bytes.size());
  CHECK(core::compute_relocation(local_btf, flavor_btf, lroot, "0:0",
                                 core::CoreReloKind::FieldByteOffset, result));
  CHECK(result.value == 4u);

  // Field names may carry flavors as well.
  BtfBuilder field_flavor;
  const uint32_t gi32 = field_flavor.add_int("int", 4, true);
  field_flavor.add_struct("g", 8, {{"pad", gi32, 0, 0}, {"a___v2", gi32, 32, 0}});
  const std::vector<uint8_t> field_bytes = field_flavor.build();
  core::Btf field_btf(field_bytes.data(), field_bytes.size());
  BtfBuilder local_g;
  const uint32_t hgi32 = local_g.add_int("int", 4, true);
  const uint32_t groot = local_g.add_struct("g", 4, {{"a", hgi32, 0, 0}});
  const std::vector<uint8_t> local_g_bytes = local_g.build();
  core::Btf local_g_btf(local_g_bytes.data(), local_g_bytes.size());
  CHECK(core::compute_relocation(local_g_btf, field_btf, groot, "0:0",
                                 core::CoreReloKind::FieldByteOffset, result));
  CHECK(result.value == 4u);

  BtfBuilder field_exact;
  const uint32_t ei32 = field_exact.add_int("int", 4, true);
  field_exact.add_struct(
      "g", 8, {{"a", ei32, 0, 0}, {"a___v2", ei32, 32, 0}});
  const std::vector<uint8_t> field_exact_bytes = field_exact.build();
  core::Btf field_exact_btf(field_exact_bytes.data(), field_exact_bytes.size());
  CHECK(core::compute_relocation(local_g_btf, field_exact_btf, groot, "0:0",
                                 core::CoreReloKind::FieldByteOffset, result));
  CHECK(result.value == 0u);
}

void test_missing_and_incompatible() {
  BtfBuilder local;
  const uint32_t li32 = local.add_int("int", 4, true);
  const uint32_t lroot =
      local.add_struct("S", 8, {{"a", li32, 0, 0}, {"b", li32, 32, 0}});
  const uint32_t lmissing =
      local.add_struct("Missing", 4, {{"a", li32, 0, 0}});
  const std::vector<uint8_t> local_bytes = local.build();

  BtfBuilder target;
  const uint32_t ti32 = target.add_int("int", 4, true);
  target.add_struct("S", 4, {{"a", ti32, 0, 0}});
  const std::vector<uint8_t> missing_bytes = target.build();

  BtfBuilder wrong_type;
  const uint32_t wi32 = wrong_type.add_int("int", 4, true);
  const uint32_t wlong = wrong_type.add_int("long int", 8, true);
  wrong_type.add_struct("S", 16, {{"a", wi32, 0, 0}, {"b", wlong, 32, 0}});
  const std::vector<uint8_t> wrong_bytes = wrong_type.build();

  BtfBuilder ambiguous;
  const uint32_t ai32 = ambiguous.add_int("int", 4, true);
  const uint32_t au = ambiguous.add_union("", 4, {{"b", ai32, 0, 0}});
  ambiguous.add_struct("S", 8, {{"", au, 0, 0}, {"b", ai32, 32, 0}});
  const std::vector<uint8_t> ambiguous_bytes = ambiguous.build();

  core::Btf local_btf(local_bytes.data(), local_bytes.size());
  core::Btf missing_btf(missing_bytes.data(), missing_bytes.size());
  core::Btf wrong_btf(wrong_bytes.data(), wrong_bytes.size());
  core::Btf ambiguous_btf(ambiguous_bytes.data(), ambiguous_bytes.size());

  core::CoreReloResult result;
  CHECK(core::compute_relocation(local_btf, missing_btf, lroot, "0:1",
                                 core::CoreReloKind::FieldExists, result));
  CHECK(result.ok);
  CHECK(!result.field_exists);
  CHECK(result.value == 0u);

  CHECK(!core::compute_relocation(local_btf, missing_btf, lroot, "0:1",
                                  core::CoreReloKind::FieldByteOffset, result));
  CHECK(!result.ok);

  CHECK(core::compute_relocation(local_btf, wrong_btf, lroot, "0:1",
                                 core::CoreReloKind::FieldExists, result));
  CHECK(result.ok);
  CHECK(result.value == 0u);

  CHECK(!core::compute_relocation(local_btf, ambiguous_btf, lroot, "0:1",
                                  core::CoreReloKind::FieldExists, result));
  CHECK(!result.ok);
  CHECK(!result.error.empty());

  CHECK(core::compute_relocation(local_btf, missing_btf, lmissing, "0:0",
                                 core::CoreReloKind::FieldExists, result));
  CHECK(result.value == 0u);
}

void test_enums() {
  BtfBuilder local;
  const uint32_t lenum =
      local.add_enum("E", 4, {{"A", 0}, {"B", 1}, {"C", -2}});
  const uint32_t le64 =
      local.add_enum64("E64", 8, {{"BIG", 0x123456789LL}, {"NEG", -2}});
  const std::vector<uint8_t> local_bytes = local.build();

  BtfBuilder target;
  target.add_enum("E", 4, {{"B", 5}, {"A", 7}, {"C", -9}});
  const uint32_t te64 =
      target.add_enum64("E64", 8, {{"BIG", 0x100000002LL}, {"NEG", -5}});
  (void)te64;
  const std::vector<uint8_t> target_bytes = target.build();

  core::Btf local_btf(local_bytes.data(), local_bytes.size());
  core::Btf target_btf(target_bytes.data(), target_bytes.size());
  CHECK(local_btf.valid());
  CHECK(target_btf.valid());

  core::CoreReloResult result;
  CHECK(core::compute_relocation(local_btf, target_btf, lenum, "1",
                                 core::CoreReloKind::EnumvalValue, result));
  CHECK(result.ok);
  CHECK(result.field_exists);
  CHECK(result.value == 5u);

  CHECK(core::compute_relocation(local_btf, target_btf, lenum, "2",
                                 core::CoreReloKind::EnumvalValue, result));
  CHECK(result.value == core::i64_as_u64(-9));

  std::vector<uint64_t> alu(1, 0u);
  alu[0] = make_insn(0x07, 0, 0);
  CHECK(core::relocate_bpf_instruction(
      local_btf, target_btf, lenum, "1", core::CoreReloKind::EnumvalValue,
      alu.data(), alu.size(), 0, result));
  CHECK(core::load_bpf_insn(alu[0]).imm == 5);

  alu[0] = make_insn(0x07, 0, 0);
  CHECK(core::relocate_bpf_instruction(
      local_btf, target_btf, lenum, "2", core::CoreReloKind::EnumvalValue,
      alu.data(), alu.size(), 0, result));
  CHECK(core::load_bpf_insn(alu[0]).imm == -9);

  std::vector<uint64_t> imm64(2, 0u);
  imm64[0] = make_insn(0x18, 0, 0);
  imm64[1] = 0u;
  CHECK(core::relocate_bpf_instruction(
      local_btf, target_btf, le64, "0", core::CoreReloKind::EnumvalValue,
      imm64.data(), imm64.size(), 0, result));
  CHECK(result.value == 0x100000002u);
  const core::BpfInsn low = core::load_bpf_insn(imm64[0]);
  const core::BpfInsn high = core::load_bpf_insn(imm64[1]);
  CHECK(low.code == 0x18u);
  CHECK(static_cast<uint32_t>(low.imm) == 2u);
  CHECK(static_cast<uint32_t>(high.imm) == 1u);
  CHECK(high.code == 0u);

  imm64[0] = make_insn(0x18, 0, 0);
  imm64[1] = 0u;
  CHECK(core::relocate_bpf_instruction(
      local_btf, target_btf, le64, "1", core::CoreReloKind::EnumvalValue,
      imm64.data(), imm64.size(), 0, result));
  CHECK(result.value == core::i64_as_u64(-5));
  CHECK(static_cast<uint32_t>(core::load_bpf_insn(imm64[0]).imm) == 0xFFFFFFFBu);
  CHECK(static_cast<uint32_t>(core::load_bpf_insn(imm64[1]).imm) == 0xFFFFFFFFu);

  BtfBuilder missing;
  missing.add_enum("E", 4, {{"Z", 1}});
  const std::vector<uint8_t> missing_bytes = missing.build();
  core::Btf missing_btf(missing_bytes.data(), missing_bytes.size());
  CHECK(!core::compute_relocation(local_btf, missing_btf, lenum, "0",
                                  core::CoreReloKind::EnumvalValue, result));
  CHECK(!result.ok);

  BtfBuilder dup;
  dup.add_enum("E", 4, {{"A", 1}, {"A___v2", 2}});
  const std::vector<uint8_t> dup_bytes = dup.build();
  core::Btf dup_btf(dup_bytes.data(), dup_bytes.size());
  CHECK(core::compute_relocation(local_btf, dup_btf, lenum, "0",
                                 core::CoreReloKind::EnumvalValue, result));
  CHECK(result.value == 1u);

  BtfBuilder flavor_dup;
  flavor_dup.add_enum("E", 4, {{"A___v1", 1}, {"A___v2", 2}});
  const std::vector<uint8_t> flavor_dup_bytes = flavor_dup.build();
  core::Btf flavor_dup_btf(flavor_dup_bytes.data(), flavor_dup_bytes.size());
  CHECK(!core::compute_relocation(local_btf, flavor_dup_btf, lenum, "0",
                                  core::CoreReloKind::EnumvalValue, result));
  CHECK(!result.ok);
}

void test_array_index() {
  BtfBuilder local;
  const uint32_t li32 = local.add_int("int", 4, true);
  const uint32_t larray = local.add_array("", li32, li32, 4);
  const uint32_t lroot = local.add_struct("S", 16, {{"arr", larray, 0, 0}});
  const std::vector<uint8_t> local_bytes = local.build();

  BtfBuilder target;
  const uint32_t ti32 = target.add_int("int", 4, true);
  const uint32_t tlong = target.add_int("long int", 8, true);
  const uint32_t tarray = target.add_array("", ti32, ti32, 8);
  target.add_struct("S", 40, {{"pad", tlong, 0, 0}, {"arr", tarray, 64, 0}});
  const std::vector<uint8_t> target_bytes = target.build();

  core::Btf local_btf(local_bytes.data(), local_bytes.size());
  core::Btf target_btf(target_bytes.data(), target_bytes.size());
  CHECK(local_btf.valid());
  CHECK(target_btf.valid());

  core::CoreReloResult result;
  CHECK(core::compute_relocation(local_btf, target_btf, lroot, "0:0:2",
                                 core::CoreReloKind::FieldByteOffset, result));
  CHECK(result.value == 16u);
  CHECK(result.target_bit_offset == 128u);

  CHECK(!core::compute_relocation(local_btf, target_btf, lroot, "0:0:4",
                                  core::CoreReloKind::FieldByteOffset, result));
  CHECK(!result.ok);
}

void test_modifier_paths() {
  BtfBuilder local;
  const uint32_t li32 = local.add_int("int", 4, true);
  const uint32_t linner = local.add_struct("Inner", 4, {{"v", li32, 0, 0}});
  const uint32_t ltypedef = local.add_typedef("InnerT", linner);
  const uint32_t lconst = local.add_const("", ltypedef);
  const uint32_t louter =
      local.add_struct("Outer", 4, {{"inner", lconst, 0, 0}});
  const uint32_t lroot = local.add_typedef("OuterT", louter);
  const std::vector<uint8_t> local_bytes = local.build();

  BtfBuilder target;
  const uint32_t ti32 = target.add_int("int", 4, true);
  const uint32_t tinner = target.add_struct(
      "Inner", 8, {{"pad", ti32, 0, 0}, {"v", ti32, 32, 0}});
  target.add_struct("Outer", 12,
                    {{"pad", ti32, 0, 0}, {"inner", tinner, 32, 0}});
  const std::vector<uint8_t> target_bytes = target.build();

  core::Btf local_btf(local_bytes.data(), local_bytes.size());
  core::Btf target_btf(target_bytes.data(), target_bytes.size());
  CHECK(local_btf.valid());
  CHECK(target_btf.valid());

  core::CoreReloResult result;
  CHECK(core::compute_relocation(local_btf, target_btf, lroot, "0:0:0",
                                 core::CoreReloKind::FieldByteOffset, result));
  CHECK(result.value == 8u);
  CHECK(result.local_bit_offset == 0u);
  CHECK(result.target_bit_offset == 64u);
}

void test_type_compatibility() {
  BtfBuilder local;
  const uint32_t li32 = local.add_int("int", 4, true);
  const uint32_t lu32 = local.add_int("unsigned int", 4, false);
  const uint32_t llong = local.add_int("long int", 8, true);
  const uint32_t lst = local.add_struct("S", 4, {{"a", li32, 0, 0}});
  const uint32_t lun = local.add_union("U", 4, {{"a", li32, 0, 0}});
  const uint32_t la = local.add_array("", li32, li32, 4);
  const std::vector<uint8_t> lb = local.build();
  (void)lun;

  BtfBuilder target;
  const uint32_t ti32 = target.add_int("int", 4, true);
  const uint32_t tu32 = target.add_int("unsigned int", 4, false);
  const uint32_t tlong = target.add_int("long int", 8, true);
  const uint32_t tun = target.add_union("U", 4, {{"a", ti32, 0, 0}});
  const uint32_t ta = target.add_array("", tlong, ti32, 4);
  const std::vector<uint8_t> tb = target.build();

  core::Btf lbtf(lb.data(), lb.size());
  core::Btf tbtf(tb.data(), tb.size());
  CHECK(core::types_compatible(lbtf, li32, tbtf, ti32));
  CHECK(core::types_compatible(lbtf, li32, tbtf, tu32));
  CHECK(!core::types_compatible(lbtf, li32, tbtf, tlong));
  CHECK(!core::types_compatible(lbtf, lst, tbtf, tun));
  CHECK(!core::types_compatible(lbtf, la, tbtf, ta));
  (void)lu32;
  (void)llong;
}

void test_instruction_patching() {
  const ReorderFixture fixture = make_reorder_fixture();
  core::Btf local(fixture.local_bytes.data(), fixture.local_bytes.size());
  core::Btf target(fixture.target_bytes.data(), fixture.target_bytes.size());

  core::CoreReloResult result;
  CHECK(core::compute_relocation(local, target, fixture.local_root, "0:0",
                                 core::CoreReloKind::FieldByteOffset, result));

  std::vector<uint64_t> stx(1, 0u);
  stx[0] = make_insn(0x63, 0, 0);
  core::PatchStatus status = core::PatchStatus::Ok;
  CHECK(core::patch_bpf_instruction(stx.data(), stx.size(), 0, result, status));
  CHECK(status == core::PatchStatus::Ok);
  CHECK(core::load_bpf_insn(stx[0]).off == 8);

  std::vector<uint64_t> imm64(2, 0u);
  imm64[0] = make_insn(0x18, 0, 0);
  CHECK(core::patch_bpf_instruction(imm64.data(), imm64.size(), 0, result,
                                    status));
  CHECK(static_cast<uint32_t>(core::load_bpf_insn(imm64[0]).imm) == 8u);
  CHECK(core::load_bpf_insn(imm64[1]).imm == 0);

  BtfBuilder local_big;
  const uint32_t li32 = local_big.add_int("int", 4, true);
  const uint32_t lroot = local_big.add_struct("S", 8, {{"a", li32, 0, 0}});
  const std::vector<uint8_t> local_big_bytes = local_big.build();
  BtfBuilder target_big;
  const uint32_t ti32 = target_big.add_int("int", 4, true);
  target_big.add_struct("S", 40008, {{"pad", ti32, 0, 0},
                                     {"a", ti32, 320000, 0}});
  const std::vector<uint8_t> target_big_bytes = target_big.build();
  core::Btf local_big_btf(local_big_bytes.data(), local_big_bytes.size());
  core::Btf target_big_btf(target_big_bytes.data(), target_big_bytes.size());
  (void)lroot;
  (void)ti32;
  CHECK(core::compute_relocation(local_big_btf, target_big_btf, lroot, "0:0",
                                 core::CoreReloKind::FieldByteOffset, result));
  CHECK(result.value == 40000u);
  std::vector<uint64_t> ldx(1, 0u);
  ldx[0] = make_insn(0x61, 0, 0);
  CHECK(!core::patch_bpf_instruction(ldx.data(), ldx.size(), 0, result, status));
  CHECK(status == core::PatchStatus::OffsetOutOfRange);

  std::vector<uint64_t> missing_slot(1, 0u);
  missing_slot[0] = make_insn(0x18, 0, 0);
  CHECK(core::compute_relocation(local, target, fixture.local_root, "0:0",
                                 core::CoreReloKind::FieldByteOffset, result));
  CHECK(!core::patch_bpf_instruction(missing_slot.data(), missing_slot.size(), 0,
                                     result, status));
  CHECK(status == core::PatchStatus::MissingSecondSlot);

  std::vector<uint64_t> bad_second(2, 0u);
  bad_second[0] = make_insn(0x18, 0, 0);
  bad_second[1] = make_insn(0x07, 0, 0);
  CHECK(!core::patch_bpf_instruction(bad_second.data(), bad_second.size(), 0,
                                     result, status));
  CHECK(status == core::PatchStatus::BadSecondSlot);

  std::vector<uint64_t> jump(1, 0u);
  jump[0] = make_insn(0x05, 0, 0);
  CHECK(!core::patch_bpf_instruction(jump.data(), jump.size(), 0, result, status));
  CHECK(status == core::PatchStatus::UnsupportedInstruction);

  core::CoreReloResult invalid;
  CHECK(!core::patch_bpf_instruction(jump.data(), jump.size(), 0, invalid, status));
  CHECK(status == core::PatchStatus::InvalidResult);

  CHECK(!core::patch_bpf_instruction(nullptr, 0, 0, result, status));
  CHECK(status == core::PatchStatus::InvalidInstructionIndex);
}

void test_padded_header() {
  BtfBuilder builder;
  const uint32_t i32 = builder.add_int("int", 4, true);
  (void)builder.add_struct("S", 4, {{"a", i32, 0, 0}});
  std::vector<uint8_t> bytes = builder.build();
  // hdr_len larger than the minimal header: sections move with the header.
  bytes.insert(bytes.begin() + 24, 8, 0);
  put_le32(bytes, 4, 32);
  core::Btf btf(bytes.data(), bytes.size());
  CHECK(btf.valid());
  CHECK(btf.type_count() == 2u);
}

}  // namespace

int main() {
  test_parse_kinds();
  test_malformed_buffers();
  test_accessor_parse();
  test_field_reorder();
  test_anonymous_union();
  test_bitfields();
  test_flavor_matching();
  test_missing_and_incompatible();
  test_enums();
  test_array_index();
  test_modifier_paths();
  test_type_compatibility();
  test_instruction_patching();
  test_padded_header();

  if (g_failures != 0) {
    std::fprintf(stderr, "%d check(s) failed\n", g_failures);
    return 1;
  }
  std::printf("all btf_core tests passed\n");
  return 0;
}
