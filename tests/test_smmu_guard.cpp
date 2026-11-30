#include "smmu_guard/smmu_guard.hpp"

#include <array>
#include <cstdio>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

namespace {

int g_checks = 0;
int g_failures = 0;

inline const smmu::ValidationResult& diagnostics_of(
    const smmu::ValidationResult& result) {
  return result;
}

template <typename T>
const smmu::ValidationResult& diagnostics_of(
    const smmu::Result<T>& result) {
  return result.diagnostics();
}

#define CHECK(condition)                                                     \
  do {                                                                       \
    ++g_checks;                                                              \
    if (!(condition)) {                                                      \
      ++g_failures;                                                          \
      std::cerr << __FILE__ << ":" << __LINE__ << ": CHECK failed: "         \
                << #condition << "\n";                                       \
    }                                                                        \
  } while (false)

#define CHECK_MSG(condition, message)                                        \
  do {                                                                       \
    ++g_checks;                                                              \
    if (!(condition)) {                                                      \
      ++g_failures;                                                          \
      std::cerr << __FILE__ << ":" << __LINE__ << ": " << message << "\n";   \
    }                                                                        \
  } while (false)

#define CHECK_OK(expression)                                                 \
  do {                                                                       \
    ++g_checks;                                                              \
    if (!(expression).ok()) {                                                \
      ++g_failures;                                                          \
      std::cerr << __FILE__ << ":" << __LINE__ << ": expected success: "     \
                << #expression << " ";                                       \
      std::cerr << diagnostics_of(expression).summary() << "\n";             \
    }                                                                        \
  } while (false)

#define CHECK_ERROR(expression, expected_code)                               \
  do {                                                                       \
    ++g_checks;                                                              \
    if (!diagnostics_of(expression).contains(                                   \
            smmu::ErrorCode::expected_code)) {                                  \
      ++g_failures;                                                          \
      std::cerr << __FILE__ << ":" << __LINE__                              \
                << ": missing expected error " << #expected_code << ": "    \
                << #expression << " ";                                       \
      std::cerr << diagnostics_of(expression).summary() << "\n";             \
    }                                                                        \
  } while (false)

using smmu::Asid;
using smmu::CommandBuilder;
using smmu::CommandEntry;
using smmu::CommandSequenceValidator;
using smmu::ContextDescriptor;
using smmu::ContextDescriptorBuilder;
using smmu::ErrorCode;
using smmu::IsolationAuditor;
using smmu::L1StreamTableDescriptor;
using smmu::PhysicalAddress;
using smmu::StreamId;
using smmu::StreamTableEntry;
using smmu::StreamTableEntryBuilder;
using smmu::StreamTableFormat;
using smmu::StreamTableLayout;
using smmu::SubstreamId;
using smmu::TenantId;
using smmu::Vmid;

constexpr PhysicalAddress kLinearStreamTable = 0x10000ULL;
constexpr PhysicalAddress kL1StreamTable = 0x20000ULL;
constexpr PhysicalAddress kL2StreamTable = 0x30000ULL;
constexpr PhysicalAddress kLinearCdTable = 0x40000ULL;
constexpr PhysicalAddress kCdL1Table = 0x50000ULL;
constexpr PhysicalAddress kCdL2Table = 0x60000ULL;
constexpr PhysicalAddress kS2Ttb = 0x70000ULL;
constexpr PhysicalAddress kTtb0 = 0x71000ULL;
constexpr PhysicalAddress kTtb1 = 0x73000ULL;

class Fixture {
 public:
  Fixture() {
    memory_.resize(0x800000U);
    map_.add_region(0U, memory_.data(), memory_.size());
  }

  void write_u64(PhysicalAddress address, std::uint64_t value) {
    std::uint8_t bytes[8] = {};
    for (unsigned index = 0U; index < 8U; ++index) {
      bytes[index] =
          static_cast<std::uint8_t>((value >> (8U * index)) & 0xFFULL);
    }
    write(address, bytes, sizeof(bytes));
  }

  void write(PhysicalAddress address, const void* data,
             std::size_t length) {
    std::memcpy(memory_.data() + static_cast<std::size_t>(address), data,
                length);
  }

  void write_ste(PhysicalAddress table, StreamId stream_id,
                 const StreamTableEntry& ste) {
    const std::array<std::uint8_t, 64> bytes = ste.to_bytes();
    write(table + (static_cast<std::uint64_t>(stream_id) * 64ULL),
          bytes.data(), bytes.size());
  }

  void write_cd(PhysicalAddress address, const ContextDescriptor& cd) {
    const std::array<std::uint8_t, 64> bytes = cd.to_bytes();
    write(address, bytes.data(), bytes.size());
  }

  const smmu::MemoryMap& map() const {
    return map_;
  }

 private:
  std::vector<std::uint8_t> memory_;
  smmu::MemoryMap map_;
};

StreamTableLayout make_layout(StreamTableFormat format, std::uint8_t split,
                              std::uint8_t log2size, PhysicalAddress base,
                              std::uint8_t oas_bits = 32U) {
  smmu::ValidationPolicy policy;
  policy.platform.oas_bits = oas_bits;
  const smmu::Result<StreamTableLayout> result = smmu::decode_stream_table(
      base,
      smmu::encode_stream_table_base_cfg(format, split, log2size), policy);
  if (!result.ok()) {
    std::cerr << "fixture layout failed: " << result.diagnostics().summary()
              << "\n";
    return StreamTableLayout{};
  }
  return result.value();
}

StreamTableEntry make_valid_stage2_ste(Vmid vmid,
                                       PhysicalAddress s2ttb = kS2Ttb) {
  return StreamTableEntryBuilder()
      .valid()
      .config(smmu::SteConfig::Stage2Only)
      .s2_vmid(vmid)
      .s2_t0sz(16U)
      .s2_sl0(0U)
      .s2_tg(0U)
      .s2_aa64()
      .s2_ttb(s2ttb)
      .build();
}

StreamTableEntry make_valid_stage1_ste(PhysicalAddress cd_table,
                                       std::uint8_t cdmax = 3U,
                                       std::uint8_t format = 0U) {
  return StreamTableEntryBuilder()
      .valid()
      .config(smmu::SteConfig::Stage1Only)
      .s1_format(format)
      .s1_cd_max(cdmax)
      .s1_context_pointer(cd_table)
      .build();
}

StreamTableEntry make_valid_nested_ste(PhysicalAddress cd_table, Vmid vmid,
                                       std::uint8_t cdmax = 3U,
                                       PhysicalAddress s2ttb = kS2Ttb) {
  return StreamTableEntryBuilder()
      .valid()
      .config(smmu::SteConfig::Nested)
      .s1_format(0U)
      .s1_cd_max(cdmax)
      .s1_context_pointer(cd_table)
      .s2_vmid(vmid)
      .s2_t0sz(16U)
      .s2_sl0(0U)
      .s2_tg(0U)
      .s2_aa64()
      .s2_ttb(s2ttb)
      .build();
}

ContextDescriptor make_valid_cd(Asid asid, PhysicalAddress ttb0 = kTtb0) {
  return ContextDescriptorBuilder()
      .valid()
      .aa64()
      .t0sz(16U)
      .tg0(0U)
      .epd0(false)
      .t1sz(16U)
      .tg1(0U)
      .epd1(true)
      .asid(asid)
      .ttb0(ttb0)
      .ttb1(0U)
      .build();
}

void test_stream_table_configuration() {
  const std::uint64_t cfg =
      smmu::encode_stream_table_base_cfg(StreamTableFormat::Linear, 0U, 8U);

  smmu::ValidationPolicy policy;
  policy.platform.oas_bits = 32U;
  const auto valid = smmu::decode_stream_table(kLinearStreamTable, cfg, policy);
  CHECK_OK(valid);
  CHECK(valid.value().format == StreamTableFormat::Linear);
  CHECK(valid.value().capacity_stream_ids == 256ULL);
  CHECK(valid.value().table_bytes == 16384ULL);

  const auto misaligned = smmu::decode_stream_table(
      kLinearStreamTable + 8U, cfg, policy);
  CHECK(!misaligned.ok());
  CHECK_ERROR(misaligned, MisalignedPointer);

  const auto bad_split = smmu::decode_stream_table(
      kL1StreamTable,
      smmu::encode_stream_table_base_cfg(StreamTableFormat::TwoLevel, 7U, 12U),
      policy);
  CHECK(!bad_split.ok());
  CHECK_ERROR(bad_split, InvalidSplit);

  const auto bad_format = smmu::decode_stream_table(
      kL1StreamTable,
      smmu::encode_stream_table_base_cfg(static_cast<StreamTableFormat>(2U), 0U,
                                         8U),
      policy);
  CHECK(!bad_format.ok());
  CHECK_ERROR(bad_format, InvalidStreamTableFormat);

  const auto reserved = smmu::decode_stream_table(
      kLinearStreamTable, cfg | (1ULL << 63U), policy);
  CHECK(!reserved.ok());
  CHECK_ERROR(reserved, ReservedBitsSet);

  const auto two_level = smmu::decode_stream_table(
      kL1StreamTable,
      smmu::encode_stream_table_base_cfg(StreamTableFormat::TwoLevel, 6U, 10U),
      policy);
  CHECK_OK(two_level);
  CHECK(two_level.value().l1_entries == 16ULL);
  CHECK(two_level.value().leaf_entries == 64ULL);
  CHECK(two_level.value().capacity_stream_ids == 1024ULL);

  const auto split_8 = smmu::decode_stream_table(
      kL1StreamTable,
      smmu::encode_stream_table_base_cfg(StreamTableFormat::TwoLevel, 8U, 12U),
      policy);
  CHECK_OK(split_8);
  CHECK(split_8.value().leaf_entries == 256ULL);

  const auto split_10 = smmu::decode_stream_table(
      kL1StreamTable,
      smmu::encode_stream_table_base_cfg(StreamTableFormat::TwoLevel, 10U, 14U),
      policy);
  CHECK_OK(split_10);
  CHECK(split_10.value().leaf_entries == 1024ULL);
}

void test_linear_stream_table_walk() {
  Fixture fixture;
  const StreamTableLayout layout = make_layout(StreamTableFormat::Linear, 0U, 8U,
                                               kLinearStreamTable);
  CHECK(layout.capacity_stream_ids == 256ULL);

  const StreamTableEntry ste = make_valid_stage2_ste(1U);
  fixture.write_ste(kLinearStreamTable, 3U, ste);

  const auto result = smmu::read_stream_table_entry(layout, fixture.map(), 3U);
  CHECK_OK(result);
  CHECK(result.value().s2_vmid() == 1U);
  CHECK(result.value().s2_ttb() == kS2Ttb);

  const auto out_of_range =
      smmu::read_stream_table_entry(layout, fixture.map(), 256U);
  CHECK(!out_of_range.ok());
  CHECK_ERROR(out_of_range, StreamIdOutOfRange);

  const auto missing =
      smmu::read_stream_table_entry(layout, fixture.map(), 4U);
  CHECK(!missing.ok());
  CHECK_ERROR(missing, InactiveStreamTableEntry);
}

void test_two_level_stream_table_walk() {
  Fixture fixture;
  const StreamTableLayout layout = make_layout(StreamTableFormat::TwoLevel, 6U,
                                               10U, kL1StreamTable);
  CHECK(layout.l1_entries == 16ULL);

  const StreamTableEntry ste = make_valid_stage2_ste(2U);
  fixture.write_u64(kL1StreamTable,
                    L1StreamTableDescriptor::encode(7U, kL2StreamTable));
  fixture.write_ste(kL2StreamTable, 5U, ste);

  const auto result = smmu::read_stream_table_entry(layout, fixture.map(), 5U);
  CHECK_OK(result);
  CHECK(result.value().s2_vmid() == 2U);

  fixture.write_u64(kL1StreamTable,
                    L1StreamTableDescriptor::encode(8U, kL2StreamTable));
  const auto span_too_large = smmu::read_stream_table_entry(
      layout, fixture.map(), 5U);
  CHECK(!span_too_large.ok());
  CHECK_ERROR(span_too_large, SpanOutOfRange);

  fixture.write_u64(kL1StreamTable,
                    L1StreamTableDescriptor::encode(0U, kL2StreamTable));
  const auto span_zero = smmu::read_stream_table_entry(layout, fixture.map(),
                                                       5U);
  CHECK(!span_zero.ok());
  CHECK_ERROR(span_zero, SpanOutOfRange);

  fixture.write_u64(kL1StreamTable,
                    L1StreamTableDescriptor::encode(7U, kL2StreamTable + 0x40U));
  fixture.write_ste(kL2StreamTable + 0x40U, 5U, ste);
  const auto misaligned = smmu::read_stream_table_entry(layout, fixture.map(),
                                                        5U);
  CHECK(!misaligned.ok());
  CHECK_ERROR(misaligned, MisalignedPointer);

  fixture.write_u64(kL1StreamTable,
                    L1StreamTableDescriptor::encode(7U, kL2StreamTable) |
                        (1ULL << 5U));
  const auto reserved = smmu::read_stream_table_entry(layout, fixture.map(),
                                                      5U);
  CHECK(!reserved.ok());
  CHECK_ERROR(reserved, InvalidL1Descriptor);

  Fixture small_fixture;
  const StreamTableLayout small_oas =
      make_layout(StreamTableFormat::TwoLevel, 6U, 10U, kL1StreamTable, 20U);
  small_fixture.write_u64(kL1StreamTable,
                          L1StreamTableDescriptor::encode(7U, 0x100000ULL));
  const auto outside_oas =
      smmu::read_stream_table_entry(small_oas, small_fixture.map(), 5U);
  CHECK(!outside_oas.ok());
  CHECK_ERROR(outside_oas, AddressOutOfRange);

  Fixture span_fixture;
  span_fixture.write_u64(kL1StreamTable,
                         L1StreamTableDescriptor::encode(4U, kL2StreamTable));
  span_fixture.write_ste(kL2StreamTable, 20U, ste);
  const auto leaf_outside_span =
      smmu::read_stream_table_entry(layout, span_fixture.map(), 20U);
  CHECK(!leaf_outside_span.ok());
  CHECK_ERROR(leaf_outside_span, SpanOutOfRange);
}

void test_wide_two_level_stream_tables() {
  Fixture fixture;

  const StreamTableLayout split8 = make_layout(
      StreamTableFormat::TwoLevel, 8U, 12U, kL1StreamTable);
  CHECK(split8.l1_entries == 16ULL);
  fixture.write_u64(kL1StreamTable + 8U,
                    L1StreamTableDescriptor::encode(9U, kL2StreamTable));
  fixture.write_ste(kL2StreamTable, 5U, make_valid_stage2_ste(8U));
  const auto split8_result =
      smmu::read_stream_table_entry(split8, fixture.map(), 0x105U);
  CHECK_OK(split8_result);
  CHECK(split8_result.value().s2_vmid() == 8U);

  const StreamTableLayout split10 = make_layout(
      StreamTableFormat::TwoLevel, 10U, 14U, kL1StreamTable);
  CHECK(split10.l1_entries == 16ULL);
  fixture.write_u64(kL1StreamTable + 8U,
                    L1StreamTableDescriptor::encode(11U, 0x80000ULL));
  fixture.write_ste(0x80000ULL, 1U, make_valid_stage2_ste(9U));
  const auto split10_result =
      smmu::read_stream_table_entry(split10, fixture.map(), 1025U);
  CHECK_OK(split10_result);
  CHECK(split10_result.value().s2_vmid() == 9U);
}

void test_stage2_granules() {
  StreamTableEntry ste16k = StreamTableEntryBuilder()
                                .valid()
                                .config(smmu::SteConfig::Stage2Only)
                                .s2_vmid(4U)
                                .s2_t0sz(16U)
                                .s2_sl0(2U)
                                .s2_tg(2U)
                                .s2_aa64()
                                .s2_ttb(kS2Ttb)
                                .build();
  CHECK_OK(smmu::validate_stream_table_entry(ste16k, 12U));

  StreamTableEntry ste64k = StreamTableEntryBuilder()
                                .valid()
                                .config(smmu::SteConfig::Stage2Only)
                                .s2_vmid(4U)
                                .s2_t0sz(16U)
                                .s2_sl0(1U)
                                .s2_tg(1U)
                                .s2_aa64()
                                .s2_ttb(kS2Ttb)
                                .build();
  CHECK_OK(smmu::validate_stream_table_entry(ste64k, 13U));
}

void test_ste_configuration_checks() {
  const StreamId sid = 7U;

  const auto bypass = StreamTableEntryBuilder()
                          .valid()
                          .config(smmu::SteConfig::Bypass)
                          .build();
  const auto bypass_result =
      smmu::validate_stream_table_entry(bypass, sid);
  CHECK(!bypass_result.ok());
  CHECK_ERROR(bypass_result, BypassForbidden);

  const auto inactive = StreamTableEntryBuilder()
                            .valid(false)
                            .config(smmu::SteConfig::Stage2Only)
                            .build();
  const auto inactive_result =
      smmu::validate_stream_table_entry(inactive, sid);
  CHECK(!inactive_result.ok());
  CHECK_ERROR(inactive_result, InactiveStreamTableEntry);

  const auto s1_bypass = StreamTableEntryBuilder()
                             .valid()
                             .config(smmu::SteConfig::S1BypassS2Translate)
                             .build();
  const auto s1_bypass_result =
      smmu::validate_stream_table_entry(s1_bypass, sid);
  CHECK(!s1_bypass_result.ok());
  CHECK_ERROR(s1_bypass_result, InvalidSteConfig);

  const auto stage2 = make_valid_stage2_ste(3U);
  CHECK_OK(smmu::validate_stream_table_entry(stage2, sid));

  std::array<std::uint64_t, 8> reserved_words =
      make_valid_stage2_ste(3U).words();
  reserved_words[0] |= 1ULL << 56U;
  const StreamTableEntry reserved(reserved_words);
  const auto reserved_result =
      smmu::validate_stream_table_entry(reserved, sid);
  CHECK(!reserved_result.ok());
  CHECK_ERROR(reserved_result, ReservedBitsSet);

  std::array<std::uint64_t, 8> tail_reserved_words =
      make_valid_stage2_ste(3U).words();
  tail_reserved_words[7] = 1ULL;
  const StreamTableEntry tail_reserved(tail_reserved_words);
  const auto tail_reserved_result =
      smmu::validate_stream_table_entry(tail_reserved, sid);
  CHECK(!tail_reserved_result.ok());
  CHECK_ERROR(tail_reserved_result, ReservedBitsSet);

  const auto bad_granule = StreamTableEntryBuilder()
                               .valid()
                               .config(smmu::SteConfig::Stage2Only)
                               .s2_vmid(3U)
                               .s2_t0sz(16U)
                               .s2_tg(3U)
                               .s2_aa64()
                               .s2_ttb(kS2Ttb)
                               .build();
  const auto bad_granule_result =
      smmu::validate_stream_table_entry(bad_granule, sid);
  CHECK(!bad_granule_result.ok());
  CHECK_ERROR(bad_granule_result, InvalidTranslationGranule);

  StreamTableEntry bad_t0sz_entry =
      StreamTableEntryBuilder().valid().config(smmu::SteConfig::Stage2Only)
          .s2_vmid(3U)
          .s2_t0sz(40U)
          .s2_sl0(0U)
          .s2_tg(0U)
          .s2_aa64()
          .s2_ttb(kS2Ttb)
          .build();
  const auto bad_t0sz_result =
      smmu::validate_stream_table_entry(bad_t0sz_entry, sid);
  CHECK(!bad_t0sz_result.ok());
  CHECK_ERROR(bad_t0sz_result, InvalidT0Sz);

  const auto bad_sl0 = StreamTableEntryBuilder()
                           .valid()
                           .config(smmu::SteConfig::Stage2Only)
                           .s2_vmid(3U)
                           .s2_t0sz(16U)
                           .s2_sl0(3U)
                           .s2_tg(0U)
                           .s2_aa64()
                           .s2_ttb(kS2Ttb)
                           .build();
  const auto bad_sl0_result =
      smmu::validate_stream_table_entry(bad_sl0, sid);
  CHECK(!bad_sl0_result.ok());
  CHECK_ERROR(bad_sl0_result, InvalidSl0);

  const auto no_aa64 = StreamTableEntryBuilder()
                           .valid()
                           .config(smmu::SteConfig::Stage2Only)
                           .s2_vmid(3U)
                           .s2_t0sz(16U)
                           .s2_tg(0U)
                           .s2_aa64(false)
                           .s2_ttb(kS2Ttb)
                           .build();
  const auto no_aa64_result =
      smmu::validate_stream_table_entry(no_aa64, sid);
  CHECK(!no_aa64_result.ok());
  CHECK_ERROR(no_aa64_result, Aarch64Required);

  const auto bad_ttb = StreamTableEntryBuilder()
                           .valid()
                           .config(smmu::SteConfig::Stage2Only)
                           .s2_vmid(3U)
                           .s2_t0sz(16U)
                           .s2_tg(0U)
                           .s2_aa64()
                           .s2_ttb(kS2Ttb + 0x10U)
                           .build();
  const auto bad_ttb_result =
      smmu::validate_stream_table_entry(bad_ttb, sid);
  CHECK(!bad_ttb_result.ok());
  CHECK_ERROR(bad_ttb_result, MisalignedPointer);

  const auto zero_ttb = StreamTableEntryBuilder()
                            .valid()
                            .config(smmu::SteConfig::Stage2Only)
                            .s2_vmid(3U)
                            .s2_t0sz(16U)
                            .s2_tg(0U)
                            .s2_aa64()
                            .s2_ttb(0U)
                            .build();
  const auto zero_ttb_result =
      smmu::validate_stream_table_entry(zero_ttb, sid);
  CHECK(!zero_ttb_result.ok());
  CHECK_ERROR(zero_ttb_result, InvalidStage2Root);

  const auto too_many_cds = StreamTableEntryBuilder()
                                .valid()
                                .config(smmu::SteConfig::Stage1Only)
                                .s1_format(0U)
                                .s1_cd_max(21U)
                                .s1_context_pointer(kLinearCdTable)
                                .build();
  const auto too_many_cds_result =
      smmu::validate_stream_table_entry(too_many_cds, sid);
  CHECK(!too_many_cds_result.ok());
  CHECK_ERROR(too_many_cds_result, InvalidS1CdMax);

  const auto bad_context_ptr = StreamTableEntryBuilder()
                                   .valid()
                                   .config(smmu::SteConfig::Stage1Only)
                                   .s1_format(0U)
                                   .s1_cd_max(3U)
                                   .s1_context_pointer(0x100000ULL)
                                   .build();
  smmu::ValidationPolicy narrow_oas;
  narrow_oas.platform.oas_bits = 20U;
  const auto bad_context_result =
      smmu::validate_stream_table_entry(bad_context_ptr, sid, narrow_oas);
  CHECK(!bad_context_result.ok());
  CHECK_ERROR(bad_context_result, AddressOutOfRange);

  const auto valid_stage1 = make_valid_stage1_ste(kLinearCdTable);
  CHECK_OK(smmu::validate_stream_table_entry(valid_stage1, sid));
}

void test_context_descriptor_checks() {
  const ContextDescriptor valid = make_valid_cd(5U);
  CHECK_OK(smmu::validate_context_descriptor(valid));
  CHECK(valid.asid() == 5U);
  CHECK(valid.ttb0() == kTtb0);

  const auto with_mair = ContextDescriptorBuilder()
                             .valid()
                             .aa64()
                             .t0sz(16U)
                             .tg0(0U)
                             .epd1(true)
                             .asid(5U)
                             .ttb0(kTtb0)
                             .mair(0x00000000000044FFULL)
                             .build();
  CHECK_OK(smmu::validate_context_descriptor(with_mair));
  CHECK(with_mair.mair() == 0x00000000000044FFULL);

  const auto no_aa64 = ContextDescriptorBuilder()
                           .valid()
                           .aa64(false)
                           .t0sz(16U)
                           .tg0(0U)
                           .epd1(true)
                           .asid(5U)
                           .ttb0(kTtb0)
                           .build();
  const auto no_aa64_result = smmu::validate_context_descriptor(no_aa64);
  CHECK(!no_aa64_result.ok());
  CHECK_ERROR(no_aa64_result, Aarch64Required);

  const auto both_epd = ContextDescriptorBuilder()
                            .valid()
                            .aa64()
                            .t0sz(16U)
                            .tg0(0U)
                            .epd0(true)
                            .t1sz(16U)
                            .tg1(0U)
                            .epd1(true)
                            .asid(5U)
                            .build();
  const auto both_epd_result = smmu::validate_context_descriptor(both_epd);
  CHECK(!both_epd_result.ok());
  CHECK_ERROR(both_epd_result, EpdMisconfiguration);

  const auto bad_granule = ContextDescriptorBuilder()
                               .valid()
                               .aa64()
                               .t0sz(16U)
                               .tg0(3U)
                               .epd1(true)
                               .asid(5U)
                               .ttb0(kTtb0)
                               .build();
  const auto bad_granule_result =
      smmu::validate_context_descriptor(bad_granule);
  CHECK(!bad_granule_result.ok());
  CHECK_ERROR(bad_granule_result, InvalidTranslationGranule);

  const auto bad_tsz = ContextDescriptorBuilder()
                           .valid()
                           .aa64()
                           .t0sz(40U)
                           .tg0(0U)
                           .epd1(true)
                           .asid(5U)
                           .ttb0(kTtb0)
                           .build();
  const auto bad_tsz_result = smmu::validate_context_descriptor(bad_tsz);
  CHECK(!bad_tsz_result.ok());
  CHECK_ERROR(bad_tsz_result, InvalidT0Sz);

  const auto bad_ttb = ContextDescriptorBuilder()
                           .valid()
                           .aa64()
                           .t0sz(16U)
                           .tg0(0U)
                           .epd1(true)
                           .asid(5U)
                           .ttb0(kTtb0 + 0x10U)
                           .build();
  const auto bad_ttb_result = smmu::validate_context_descriptor(bad_ttb);
  CHECK(!bad_ttb_result.ok());
  CHECK_ERROR(bad_ttb_result, MisalignedPointer);

  const auto reserved = ContextDescriptorBuilder()
                            .valid()
                            .aa64()
                            .t0sz(16U)
                            .tg0(0U)
                            .epd1(true)
                            .asid(5U)
                            .ttb0(kTtb0)
                            .raw_word(4U, 1ULL)
                            .build();
  const auto reserved_result = smmu::validate_context_descriptor(reserved);
  CHECK(!reserved_result.ok());
  CHECK_ERROR(reserved_result, ReservedBitsSet);

  const auto invalid = ContextDescriptorBuilder()
                           .valid(false)
                           .aa64()
                           .t0sz(16U)
                           .tg0(0U)
                           .epd1(true)
                           .asid(5U)
                           .ttb0(kTtb0)
                           .build();
  const auto invalid_result = smmu::validate_context_descriptor(invalid);
  CHECK(!invalid_result.ok());
  CHECK_ERROR(invalid_result, ContextDescriptorInvalid);
}

void test_context_descriptor_table_walk() {
  Fixture fixture;
  fixture.write_cd(kLinearCdTable, make_valid_cd(5U));
  fixture.write_cd(kLinearCdTable + 64U, make_valid_cd(6U, kTtb1));

  const StreamTableEntry ste = make_valid_stage1_ste(kLinearCdTable, 3U);
  const auto valid = smmu::read_context_descriptor(ste, fixture.map(), 0U);
  CHECK_OK(valid);
  CHECK(valid.value().asid() == 5U);

  const auto valid_ssid1 =
      smmu::read_context_descriptor(ste, fixture.map(), 1U);
  CHECK_OK(valid_ssid1);
  CHECK(valid_ssid1.value().asid() == 6U);

  const auto out_of_bounds =
      smmu::read_context_descriptor(ste, fixture.map(), 8U);
  CHECK(!out_of_bounds.ok());
  CHECK_ERROR(out_of_bounds, ContextTableOutOfBounds);

  const StreamTableEntry two_level_ste =
      make_valid_stage1_ste(kCdL1Table, 11U, 1U);
  fixture.write_u64(kCdL1Table + 8U,
                    smmu::CdL1Descriptor::encode(true, kCdL2Table));
  fixture.write_cd(kCdL2Table + (3U * 64U), make_valid_cd(7U, kTtb1));

  const auto two_level_valid =
      smmu::read_context_descriptor(two_level_ste, fixture.map(), 1027U);
  CHECK_OK(two_level_valid);
  CHECK(two_level_valid.value().asid() == 7U);

  const auto two_level_oob =
      smmu::read_context_descriptor(two_level_ste, fixture.map(), 2048U);
  CHECK(!two_level_oob.ok());
  CHECK_ERROR(two_level_oob, ContextTableOutOfBounds);

  fixture.write_u64(kCdL1Table + 8U,
                    smmu::CdL1Descriptor::encode(false, kCdL2Table));
  const auto l1_invalid =
      smmu::read_context_descriptor(two_level_ste, fixture.map(), 1027U);
  CHECK(!l1_invalid.ok());
  CHECK_ERROR(l1_invalid, InvalidContextDescriptor);

  fixture.write_u64(kCdL1Table + 8U,
                    smmu::CdL1Descriptor::encode(true, kCdL2Table) | 2ULL);
  const auto l2_misaligned =
      smmu::read_context_descriptor(two_level_ste, fixture.map(), 1027U);
  CHECK(!l2_misaligned.ok());
  CHECK_ERROR(l2_misaligned, ReservedBitsSet);

  fixture.write_u64(kCdL1Table + 8U,
                    smmu::CdL1Descriptor::encode(true, kCdL2Table) | 2ULL);
  const auto l1_reserved =
      smmu::read_context_descriptor(two_level_ste, fixture.map(), 1027U);
  CHECK(!l1_reserved.ok());
  CHECK_ERROR(l1_reserved, ReservedBitsSet);
}

void test_isolation_auditor() {
  Fixture vmid_fixture;
  const StreamTableLayout layout = make_layout(StreamTableFormat::Linear, 0U, 8U,
                                               kLinearStreamTable);
  vmid_fixture.write_ste(kLinearStreamTable, 10U, make_valid_stage2_ste(1U));
  vmid_fixture.write_ste(kLinearStreamTable, 11U, make_valid_stage2_ste(1U));

  {
    IsolationAuditor auditor;
    CHECK_OK(auditor.verify(layout, vmid_fixture.map(), 10U, 1U));
    const auto conflict = auditor.verify(layout, vmid_fixture.map(), 11U, 2U);
    CHECK(!conflict.ok());
    CHECK_ERROR(conflict, VmidConflict);
  }

  {
    IsolationAuditor auditor;
    CHECK_OK(auditor.verify(layout, vmid_fixture.map(), 10U, 1U));
    const auto conflict = auditor.verify(layout, vmid_fixture.map(), 11U, 1U);
    CHECK_OK(conflict);
  }

  Fixture tenant_vmid_fixture;
  tenant_vmid_fixture.write_ste(kLinearStreamTable, 12U,
                                make_valid_stage2_ste(1U));
  tenant_vmid_fixture.write_ste(kLinearStreamTable, 13U,
                                make_valid_stage2_ste(2U));
  {
    IsolationAuditor auditor;
    CHECK_OK(auditor.verify(layout, tenant_vmid_fixture.map(), 12U, 1U));
    const auto conflict =
        auditor.verify(layout, tenant_vmid_fixture.map(), 13U, 1U);
    CHECK(!conflict.ok());
    CHECK_ERROR(conflict, VmidConflict);
  }

  Fixture asid_fixture;
  asid_fixture.write_ste(kLinearStreamTable, 20U,
                         make_valid_nested_ste(kLinearCdTable, 1U));
  asid_fixture.write_ste(kLinearStreamTable, 21U,
                         make_valid_nested_ste(kLinearCdTable, 1U));
  asid_fixture.write_cd(kLinearCdTable, make_valid_cd(5U, kTtb0));
  asid_fixture.write_cd(kLinearCdTable + 64U, make_valid_cd(5U, kTtb1));
  {
    IsolationAuditor auditor;
    CHECK_OK(auditor.verify(layout, asid_fixture.map(), 20U, 1U, 0U));
    const auto conflict =
        auditor.verify(layout, asid_fixture.map(), 21U, 1U, 1U);
    CHECK(!conflict.ok());
    CHECK_ERROR(conflict, AsidConflict);
  }

  Fixture nested_ok_fixture;
  nested_ok_fixture.write_ste(kLinearStreamTable, 24U,
                              make_valid_nested_ste(kLinearCdTable, 1U));
  nested_ok_fixture.write_ste(kLinearStreamTable, 25U,
                              make_valid_nested_ste(kLinearCdTable, 1U));
  nested_ok_fixture.write_cd(kLinearCdTable, make_valid_cd(11U, kTtb0));
  nested_ok_fixture.write_cd(kLinearCdTable + 64U, make_valid_cd(12U, kTtb1));
  {
    IsolationAuditor auditor;
    CHECK_OK(auditor.verify(layout, nested_ok_fixture.map(), 24U, 1U, 0U));
    CHECK_OK(auditor.verify(layout, nested_ok_fixture.map(), 25U, 1U, 1U));
  }

  Fixture s1_asid_fixture;
  s1_asid_fixture.write_ste(kLinearStreamTable, 30U,
                            make_valid_stage1_ste(kLinearCdTable, 3U));
  s1_asid_fixture.write_ste(kLinearStreamTable, 31U,
                            make_valid_stage1_ste(kLinearCdTable, 3U));
  s1_asid_fixture.write_cd(kLinearCdTable, make_valid_cd(5U, kTtb0));
  s1_asid_fixture.write_cd(kLinearCdTable + 64U, make_valid_cd(5U, kTtb1));
  {
    IsolationAuditor auditor;
    CHECK_OK(auditor.verify(layout, s1_asid_fixture.map(), 30U, 1U, 0U));
    const auto conflict =
        auditor.verify(layout, s1_asid_fixture.map(), 31U, 2U, 1U);
    CHECK(!conflict.ok());
    CHECK_ERROR(conflict, AsidConflict);
  }

  Fixture bypass_fixture;
  bypass_fixture.write_ste(kLinearStreamTable, 40U,
                           StreamTableEntryBuilder()
                               .valid()
                               .config(smmu::SteConfig::Bypass)
                               .build());
  {
    IsolationAuditor auditor;
    const auto bypass =
        auditor.verify(layout, bypass_fixture.map(), 40U, 1U);
    CHECK(!bypass.ok());
    CHECK_ERROR(bypass, BypassForbidden);
  }

  Fixture range_fixture;
  range_fixture.write_ste(kLinearStreamTable, 50U,
                          make_valid_stage2_ste(5U));
  {
    IsolationAuditor auditor;
    const auto range =
        auditor.verify_active_range(layout, range_fixture.map(), 50U, 2U, 1U);
    CHECK(!range.ok());
    CHECK_ERROR(range, InactiveStreamTableEntry);
  }

  Fixture range_ok_fixture;
  range_ok_fixture.write_ste(kLinearStreamTable, 52U,
                             make_valid_stage2_ste(6U));
  range_ok_fixture.write_ste(kLinearStreamTable, 53U,
                             make_valid_stage2_ste(6U));
  {
    IsolationAuditor auditor;
    CHECK_OK(auditor.verify_active_range(layout, range_ok_fixture.map(), 52U,
                                         2U, 1U));
  }
}

void test_command_encoding_and_validation() {
  const CommandEntry ste = CommandBuilder::cfgi_ste(3U, true);
  CHECK(ste.opcode() == smmu::CmdOpcode::CfgiSte);
  CHECK(ste.sid_field() == 3U);
  CHECK(ste.leaf());
  CHECK_OK(smmu::validate_command_entry(ste));

  const CommandEntry cd = CommandBuilder::cfgi_cd(4U, 7U);
  CHECK(cd.opcode() == smmu::CmdOpcode::CfgiCd);
  CHECK(cd.ssv());
  CHECK(cd.ssid_field() == 7U);
  CHECK_OK(smmu::validate_command_entry(cd));

  const CommandEntry asid = CommandBuilder::tlbi_nh_asid(2U, 9U);
  CHECK(asid.opcode() == smmu::CmdOpcode::TlbiNhAsid);
  CHECK(asid.vmid_field() == 2U);
  CHECK(asid.asid_field() == 9U);
  CHECK_OK(smmu::validate_command_entry(asid));

  const CommandEntry ipa = CommandBuilder::tlbi_s2_ipa(3U, 0x1000ULL);
  CHECK(ipa.opcode() == smmu::CmdOpcode::TlbiS2Ipa);
  CHECK(ipa.vmid_field() == 3U);
  CHECK(ipa.ipa_field() == 0x1000ULL);
  CHECK_OK(smmu::validate_command_entry(ipa));

  const CommandEntry sync = CommandBuilder::sync();
  CHECK(sync.opcode() == smmu::CmdOpcode::Sync);
  CHECK_OK(smmu::validate_command_entry(sync));

  const std::array<std::uint8_t, 16> bytes = cd.to_bytes();
  const auto parsed = CommandEntry::from_bytes(bytes.data());
  CHECK_OK(parsed);
  CHECK(parsed.value().sid_field() == 4U);
  CHECK(parsed.value().ssid_field() == 7U);

  const CommandEntry unknown({0x99ULL, 0ULL});
  const auto unknown_result = smmu::validate_command_entry(unknown);
  CHECK(!unknown_result.ok());
  CHECK_ERROR(unknown_result, UnknownCommand);
}

void test_command_sequence_validation() {
  {
    CommandSequenceValidator validator;
    validator.note_ste_write(3U);
    validator.require_stage1_invalidation(1U, 5U);
    CHECK_OK(validator.feed(CommandBuilder::cfgi_ste(3U)));
    CHECK_OK(validator.feed(CommandBuilder::tlbi_nh_asid(1U, 5U)));
    validator.feed(CommandBuilder::sync());
    CHECK_OK(validator.finish());
  }

  {
    CommandSequenceValidator validator;
    validator.note_cd_write(4U, 7U);
    validator.require_stage1_invalidation(2U, 9U);
    CHECK_OK(validator.feed(CommandBuilder::cfgi_cd(4U, 7U)));
    CHECK_OK(validator.feed(CommandBuilder::tlbi_nh_asid(2U, 9U)));
    validator.feed(CommandBuilder::sync());
    CHECK_OK(validator.finish());
  }

  {
    CommandSequenceValidator validator;
    validator.note_ste_write(3U);
    validator.feed(CommandBuilder::sync());
    const auto result = validator.finish();
    CHECK(!result.ok());
    CHECK_ERROR(result, MissingInvalidation);
  }

  {
    CommandSequenceValidator validator;
    validator.note_ste_write(5U);
    CHECK_OK(validator.feed(CommandBuilder::cfgi_ste(5U)));
    const auto result = validator.finish();
    CHECK(!result.ok());
    CHECK_ERROR(result, MissingSync);
  }

  {
    CommandSequenceValidator validator;
    validator.note_cd_write(6U, 8U);
    CHECK_OK(validator.feed(CommandBuilder::cfgi_cd(6U, 8U)));
    CHECK_OK(validator.feed(CommandBuilder::sync()));
    CHECK_OK(validator.finish());
  }

  {
    CommandSequenceValidator validator;
    validator.require_tenant_reclaim(3U);
    CHECK_OK(validator.feed(CommandBuilder::tlbi_s12_vmall(3U)));
    CHECK_OK(validator.feed(CommandBuilder::sync()));
    CHECK_OK(validator.finish());
  }

  {
    CommandSequenceValidator validator;
    validator.require_tenant_reclaim(3U);
    validator.feed(CommandBuilder::tlbi_s2_ipa(3U, 0x2000ULL));
    validator.feed(CommandBuilder::sync());
    const auto result = validator.finish();
    CHECK(!result.ok());
    CHECK_ERROR(result, MissingInvalidation);
  }

  {
    CommandSequenceValidator validator;
    validator.require_page_reuse(3U, 0x1000ULL, 4096ULL);
    CHECK_OK(validator.feed(CommandBuilder::tlbi_s2_ipa(3U, 0x1000ULL)));
    CHECK_OK(validator.feed(CommandBuilder::sync()));
    CHECK_OK(validator.finish());
  }

  {
    CommandSequenceValidator validator;
    validator.require_page_reuse(3U, 0x1000ULL, 4096ULL);
    validator.feed(CommandBuilder::tlbi_s2_ipa(3U, 0x2000ULL));
    validator.feed(CommandBuilder::sync());
    const auto result = validator.finish();
    CHECK(!result.ok());
    CHECK_ERROR(result, MissingInvalidation);
  }

  {
    CommandSequenceValidator validator;
    validator.note_ste_write(7U);
    CHECK_OK(validator.feed(CommandBuilder::cfgi_all()));
    CHECK_OK(validator.feed(CommandBuilder::sync()));
    CHECK_OK(validator.finish());
  }
}

void run_test(const char* name, void (*function)()) {
  const int before = g_failures;
  function();
  if (g_failures == before) {
    std::cout << "[PASS] " << name << "\n";
  } else {
    std::cout << "[FAIL] " << name << "\n";
  }
}

}  // namespace

int main() {
  run_test("stream table configuration", test_stream_table_configuration);
  run_test("linear stream table walk", test_linear_stream_table_walk);
  run_test("2-level stream table walk", test_two_level_stream_table_walk);
  run_test("wide 2-level stream tables", test_wide_two_level_stream_tables);
  run_test("Stage-2 granules", test_stage2_granules);
  run_test("STE configuration checks", test_ste_configuration_checks);
  run_test("CD configuration checks", test_context_descriptor_checks);
  run_test("CD table walk", test_context_descriptor_table_walk);
  run_test("tenant isolation audit", test_isolation_auditor);
  run_test("command encoding", test_command_encoding_and_validation);
  run_test("command sequence validation", test_command_sequence_validation);

  std::cout << g_checks << " checks, " << g_failures << " failures\n";
  return g_failures == 0 ? 0 : 1;
}
