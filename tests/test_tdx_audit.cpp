#include "tdx_audit/tdx_memory_audit.hpp"

#include <iostream>
#include <string>

using namespace tdx_audit;

namespace {

int g_check_count = 0;
int g_failure_count = 0;

void printAuditResult(const AuditResult &result) {
  for (const AuditViolation &violation : result.violations()) {
    std::cerr << "    [" << toString(violation.code) << "] "
              << violation.message << '\n';
  }
}

#define CHECK(condition)                                                       \
  do {                                                                         \
    ++g_check_count;                                                           \
    if (!(condition)) {                                                        \
      ++g_failure_count;                                                      \
      std::cerr << "CHECK failed at " << __FILE__ << ':' << __LINE__ << ": "  \
                << #condition << '\n';                                        \
    }                                                                          \
  } while (0)

#define CHECK_EQ(actual, expected)                                             \
  do {                                                                         \
    ++g_check_count;                                                           \
    auto check_actual = (actual);                                              \
    auto check_expected = (expected);                                          \
    if (!(check_actual == check_expected)) {                                    \
      ++g_failure_count;                                                      \
      std::cerr << "CHECK_EQ failed at " << __FILE__ << ':' << __LINE__       \
                << ": " << #actual << " != " << #expected << '\n';            \
    }                                                                          \
  } while (0)

#define CHECK_OK(expression)                                                   \
  do {                                                                         \
    const AuditResult check_result = (expression);                            \
    ++g_check_count;                                                           \
    if (!check_result.ok()) {                                                  \
      ++g_failure_count;                                                      \
      std::cerr << "CHECK_OK failed at " << __FILE__ << ':' << __LINE__       \
                << ": " << #expression << '\n';                               \
      printAuditResult(check_result);                                          \
    }                                                                          \
  } while (0)

#define CHECK_AUDIT_CODE(expression, expected_code)                           \
  do {                                                                         \
    const AuditResult check_result = (expression);                            \
    ++g_check_count;                                                           \
    if (check_result.ok()) {                                                  \
      ++g_failure_count;                                                      \
      std::cerr << "CHECK_AUDIT_CODE failed at " << __FILE__ << ':'           \
                << __LINE__ << ": expected " << toString(expected_code)       \
                << " but operation was accepted\n";                           \
    } else if (!check_result.has(expected_code)) {                             \
      ++g_failure_count;                                                      \
      std::cerr << "CHECK_AUDIT_CODE failed at " << __FILE__ << ':'           \
                << __LINE__ << ": expected " << toString(expected_code)       \
                << '\n';                                                      \
      printAuditResult(check_result);                                          \
    }                                                                          \
  } while (0)

constexpr std::uint64_t kTestTdrPa = 0x00100000ULL;
constexpr std::uint64_t kPromoteTdrPa = 0x00100000ULL;
constexpr std::uint64_t kPromoteGpaBase = 0x0000000000000000ULL;
constexpr std::uint64_t kPromoteHpaBase = 0x0000000000400000ULL;
constexpr std::uint64_t kPromoteEpoch = 21ULL;

void setupPromotionRange(TdxMemoryAuditor &auditor,
                         bool include_pending_child) {
  CHECK_OK(auditor.registerTd(kPromoteTdrPa));
  CHECK_OK(auditor.registerVcpu(kPromoteTdrPa, 0U));

  for (std::uint32_t index = 0; index < kPromoteChildPages; ++index) {
    const std::uint64_t offset =
        static_cast<std::uint64_t>(index) * kPageSize4K;
    const std::uint64_t gpa = kPromoteGpaBase + offset;
    const std::uint64_t hpa = kPromoteHpaBase + offset;

    AugmentRequest augment;
    augment.tdr_pa = kPromoteTdrPa;
    augment.gpa = gpa;
    augment.hpa = hpa;
    augment.accepted =
        !include_pending_child || index != 17U;
    CHECK_OK(auditor.augmentPage(augment));

    BlockRequest block;
    block.tdr_pa = kPromoteTdrPa;
    block.gpa = gpa;
    block.hpa = hpa;
    block.epoch = kPromoteEpoch;
    CHECK_OK(auditor.blockPage(block));
  }

  CHECK_OK(auditor.trackMemory(TrackRequest{kPromoteTdrPa, kPromoteEpoch}));
  CHECK_OK(auditor.recordVcpuExit(
      VcpuExitRequest{kPromoteTdrPa, 0U, kPromoteEpoch}));
}

void test_pamt_three_level_tree_and_granularity_mutex() {
  PamtTree tree;
  const std::uint64_t owner = kTestTdrPa;

  PamtEntry tdr;
  tdr.base_pa = owner;
  tdr.granularity = PageGranularity::Page4K;
  tdr.type = PamtType::Tdr;
  tdr.owner_tdr_pa = owner;
  CHECK_OK(tree.add(tdr));

  PamtEntry one_gb;
  one_gb.base_pa = 0x40000000ULL;
  one_gb.granularity = PageGranularity::Page1G;
  one_gb.type = PamtType::Reg;
  one_gb.owner_tdr_pa = owner;
  CHECK_OK(tree.add(one_gb));

  PamtEntry two_mb_inside_one_gb;
  two_mb_inside_one_gb.base_pa = 0x40200000ULL;
  two_mb_inside_one_gb.granularity = PageGranularity::Page2M;
  two_mb_inside_one_gb.type = PamtType::Reg;
  two_mb_inside_one_gb.owner_tdr_pa = owner;
  CHECK_AUDIT_CODE(tree.add(two_mb_inside_one_gb),
                   AuditCode::PamtGranularityConflict);

  PamtEntry four_k_inside_one_gb;
  four_k_inside_one_gb.base_pa = 0x40001000ULL;
  four_k_inside_one_gb.granularity = PageGranularity::Page4K;
  four_k_inside_one_gb.type = PamtType::Reg;
  four_k_inside_one_gb.owner_tdr_pa = owner;
  CHECK_AUDIT_CODE(tree.add(four_k_inside_one_gb),
                   AuditCode::PamtGranularityConflict);

  PamtEntry two_mb;
  two_mb.base_pa = 0x80000000ULL;
  two_mb.granularity = PageGranularity::Page2M;
  two_mb.type = PamtType::Reg;
  two_mb.owner_tdr_pa = owner;
  CHECK_OK(tree.add(two_mb));

  PamtEntry four_k_inside_two_mb;
  four_k_inside_two_mb.base_pa = 0x80001000ULL;
  four_k_inside_two_mb.granularity = PageGranularity::Page4K;
  four_k_inside_two_mb.type = PamtType::Reg;
  four_k_inside_two_mb.owner_tdr_pa = owner;
  CHECK_AUDIT_CODE(tree.add(four_k_inside_two_mb),
                   AuditCode::PamtGranularityConflict);

  PamtEntry four_k;
  four_k.base_pa = 0x90000000ULL;
  four_k.granularity = PageGranularity::Page4K;
  four_k.type = PamtType::Reg;
  four_k.owner_tdr_pa = owner;
  CHECK_OK(tree.add(four_k));

  PamtEntry two_mb_over_four_k;
  two_mb_over_four_k.base_pa = 0x90000000ULL;
  two_mb_over_four_k.granularity = PageGranularity::Page2M;
  two_mb_over_four_k.type = PamtType::Reg;
  two_mb_over_four_k.owner_tdr_pa = owner;
  CHECK_AUDIT_CODE(tree.add(two_mb_over_four_k),
                   AuditCode::PamtGranularityConflict);

  PamtEntry misaligned;
  misaligned.base_pa = 0x1001ULL;
  misaligned.granularity = PageGranularity::Page4K;
  misaligned.type = PamtType::Reg;
  misaligned.owner_tdr_pa = owner;
  CHECK_AUDIT_CODE(tree.add(misaligned), AuditCode::InvalidAlignment);

  CHECK_OK(tree.audit());
  CHECK_EQ(tree.entries().size(), static_cast<std::size_t>(4));
  CHECK_EQ(tree.entries(PageGranularity::Page4K).size(),
           static_cast<std::size_t>(2));
  CHECK_EQ(tree.entries(PageGranularity::Page2M).size(),
           static_cast<std::size_t>(1));
  CHECK_EQ(tree.entries(PageGranularity::Page1G).size(),
           static_cast<std::size_t>(1));
}

void test_normal_aug_block_track_remove() {
  TdxMemoryAuditor auditor;
  constexpr std::uint64_t tdr = kTestTdrPa;
  constexpr std::uint64_t gpa = 0x00000000ULL;
  constexpr std::uint64_t hpa = 0x00200000ULL;
  constexpr std::uint64_t epoch = 7ULL;

  CHECK_OK(auditor.registerTd(tdr));
  CHECK_OK(auditor.registerVcpu(tdr, 0U));

  AugmentRequest augment;
  augment.tdr_pa = tdr;
  augment.gpa = gpa;
  augment.hpa = hpa;
  augment.accepted = true;
  CHECK_OK(auditor.augmentPage(augment));

  const SeptTree *sept = auditor.sept(tdr);
  CHECK(sept != nullptr);
  const SeptEntry *mapped = sept == nullptr ? nullptr : sept->find(gpa, 4U);
  CHECK(mapped != nullptr);
  if (mapped != nullptr) {
    CHECK_EQ(mapped->state, SeptState::Mapped);
  }

  BlockRequest block;
  block.tdr_pa = tdr;
  block.gpa = gpa;
  block.hpa = hpa;
  block.epoch = epoch;
  CHECK_OK(auditor.blockPage(block));

  const SeptEntry *blocked = sept->find(gpa, 4U);
  CHECK(blocked != nullptr);
  if (blocked != nullptr) {
    CHECK_EQ(blocked->state, SeptState::Blocked);
  }

  CHECK_OK(auditor.trackMemory(TrackRequest{tdr, epoch}));
  CHECK_OK(auditor.recordVcpuExit(VcpuExitRequest{tdr, 0U, epoch}));

  RemoveRequest remove;
  remove.tdr_pa = tdr;
  remove.gpa = gpa;
  remove.hpa = hpa;
  CHECK_OK(auditor.removePage(remove));

  CHECK(sept->find(gpa, 4U) == nullptr);
  CHECK(auditor.pamt().find(hpa, PageGranularity::Page4K) == nullptr);
  CHECK_OK(auditor.audit());

  constexpr std::uint64_t pending_gpa = 0x00001000ULL;
  constexpr std::uint64_t pending_hpa = 0x00201000ULL;
  constexpr std::uint64_t pending_epoch = 8ULL;

  AugmentRequest pending_augment;
  pending_augment.tdr_pa = tdr;
  pending_augment.gpa = pending_gpa;
  pending_augment.hpa = pending_hpa;
  pending_augment.accepted = false;
  CHECK_OK(auditor.augmentPage(pending_augment));
  CHECK_EQ(sept->find(pending_gpa, 4U)->state, SeptState::Pending);

  BlockRequest pending_block;
  pending_block.tdr_pa = tdr;
  pending_block.gpa = pending_gpa;
  pending_block.hpa = pending_hpa;
  pending_block.epoch = pending_epoch;
  CHECK_OK(auditor.blockPage(pending_block));
  CHECK_EQ(sept->find(pending_gpa, 4U)->state,
           SeptState::PendingBlocked);

  CHECK_OK(auditor.trackMemory(TrackRequest{tdr, pending_epoch}));
  CHECK_OK(auditor.recordVcpuExit(
      VcpuExitRequest{tdr, 0U, pending_epoch}));

  RemoveRequest pending_remove;
  pending_remove.tdr_pa = tdr;
  pending_remove.gpa = pending_gpa;
  pending_remove.hpa = pending_hpa;
  CHECK_OK(auditor.removePage(pending_remove));
  CHECK(sept->find(pending_gpa, 4U) == nullptr);
}

void test_all_active_vcpus_must_drain_epoch() {
  TdxMemoryAuditor auditor;
  constexpr std::uint64_t tdr = kTestTdrPa;
  constexpr std::uint64_t gpa = 0x00002000ULL;
  constexpr std::uint64_t hpa = 0x00202000ULL;
  constexpr std::uint64_t epoch = 9ULL;

  CHECK_OK(auditor.registerTd(tdr));
  CHECK_OK(auditor.registerVcpu(tdr, 0U));
  CHECK_OK(auditor.registerVcpu(tdr, 1U));

  AugmentRequest augment;
  augment.tdr_pa = tdr;
  augment.gpa = gpa;
  augment.hpa = hpa;
  augment.accepted = true;
  CHECK_OK(auditor.augmentPage(augment));

  BlockRequest block;
  block.tdr_pa = tdr;
  block.gpa = gpa;
  block.hpa = hpa;
  block.epoch = epoch;
  CHECK_OK(auditor.blockPage(block));
  CHECK_OK(auditor.trackMemory(TrackRequest{tdr, epoch}));
  CHECK_OK(auditor.recordVcpuExit(VcpuExitRequest{tdr, 0U, epoch}));

  RemoveRequest remove;
  remove.tdr_pa = tdr;
  remove.gpa = gpa;
  remove.hpa = hpa;
  CHECK_AUDIT_CODE(auditor.removePage(remove),
                   AuditCode::VcpuEpochNotDrained);
  CHECK(auditor.sept(tdr)->find(gpa, 4U) != nullptr);
  CHECK(auditor.pamt().find(hpa, PageGranularity::Page4K) != nullptr);

  CHECK_OK(auditor.recordVcpuExit(VcpuExitRequest{tdr, 1U, epoch}));
  CHECK_OK(auditor.removePage(remove));
  CHECK(auditor.sept(tdr)->find(gpa, 4U) == nullptr);
}

void test_remove_without_track_or_block_is_rejected() {
  TdxMemoryAuditor auditor;
  constexpr std::uint64_t tdr = kTestTdrPa;
  constexpr std::uint64_t gpa = 0x00003000ULL;
  constexpr std::uint64_t hpa = 0x00203000ULL;
  constexpr std::uint64_t epoch = 11ULL;

  CHECK_OK(auditor.registerTd(tdr));
  CHECK_OK(auditor.registerVcpu(tdr, 0U));

  AugmentRequest augment;
  augment.tdr_pa = tdr;
  augment.gpa = gpa;
  augment.hpa = hpa;
  augment.accepted = true;
  CHECK_OK(auditor.augmentPage(augment));

  BlockRequest block;
  block.tdr_pa = tdr;
  block.gpa = gpa;
  block.hpa = hpa;
  block.epoch = epoch;
  CHECK_OK(auditor.blockPage(block));

  RemoveRequest remove;
  remove.tdr_pa = tdr;
  remove.gpa = gpa;
  remove.hpa = hpa;

  AuditResult early_remove = auditor.removePage(remove);
  CHECK_AUDIT_CODE(auditor.removePage(remove), AuditCode::MissingTrack);
  CHECK(early_remove.has(AuditCode::VcpuEpochNotDrained));
  CHECK(auditor.sept(tdr)->find(gpa, 4U) != nullptr);
  CHECK(auditor.pamt().find(hpa, PageGranularity::Page4K) != nullptr);

  CHECK_OK(auditor.trackMemory(TrackRequest{tdr, epoch}));
  CHECK_AUDIT_CODE(auditor.removePage(remove),
                   AuditCode::VcpuEpochNotDrained);

  CHECK_OK(auditor.recordVcpuExit(VcpuExitRequest{tdr, 0U, epoch}));
  CHECK_OK(auditor.removePage(remove));

  constexpr std::uint64_t unblocked_gpa = 0x00004000ULL;
  constexpr std::uint64_t unblocked_hpa = 0x00204000ULL;
  AugmentRequest unblocked_augment;
  unblocked_augment.tdr_pa = tdr;
  unblocked_augment.gpa = unblocked_gpa;
  unblocked_augment.hpa = unblocked_hpa;
  unblocked_augment.accepted = true;
  CHECK_OK(auditor.augmentPage(unblocked_augment));

  RemoveRequest missing_block_remove;
  missing_block_remove.tdr_pa = tdr;
  missing_block_remove.gpa = unblocked_gpa;
  missing_block_remove.hpa = unblocked_hpa;
  CHECK_AUDIT_CODE(auditor.removePage(missing_block_remove),
                   AuditCode::MissingBlock);

  CHECK_AUDIT_CODE(auditor.trackMemory(TrackRequest{tdr, 999ULL}),
                   AuditCode::OperationSequence);
}

void test_cross_td_pamt_alias_is_blocked() {
  TdxMemoryAuditor auditor;
  constexpr std::uint64_t tdr_one = 0x00100000ULL;
  constexpr std::uint64_t tdr_two = 0x00300000ULL;
  constexpr std::uint64_t occupied_pa = 0x00200000ULL;

  CHECK_OK(auditor.registerTd(tdr_one));
  CHECK_OK(auditor.registerTd(tdr_two));

  AugmentRequest augment;
  augment.tdr_pa = tdr_one;
  augment.gpa = 0x00000000ULL;
  augment.hpa = occupied_pa;
  augment.accepted = true;
  CHECK_OK(auditor.augmentPage(augment));

  PamtEntry rogue_control;
  rogue_control.base_pa = occupied_pa;
  rogue_control.granularity = PageGranularity::Page4K;
  rogue_control.type = PamtType::Tdcx;
  rogue_control.owner_tdr_pa = tdr_two;
  CHECK_AUDIT_CODE(auditor.addPamtEntry(rogue_control),
                   AuditCode::PamtAlias);

  PamtEntry rogue_regular;
  rogue_regular.base_pa = occupied_pa;
  rogue_regular.granularity = PageGranularity::Page4K;
  rogue_regular.type = PamtType::Reg;
  rogue_regular.owner_tdr_pa = tdr_two;
  CHECK_AUDIT_CODE(auditor.addPamtEntry(rogue_regular),
                   AuditCode::PamtAlias);

  CHECK_AUDIT_CODE(auditor.registerTd(occupied_pa), AuditCode::PamtAlias);
  CHECK(auditor.hasTd(tdr_one));
  CHECK(auditor.hasTd(tdr_two));
  CHECK(!auditor.hasTd(occupied_pa));

  const PamtEntry *original =
      auditor.pamt().find(occupied_pa, PageGranularity::Page4K);
  CHECK(original != nullptr);
  if (original != nullptr) {
    CHECK_EQ(original->type, PamtType::Reg);
    CHECK_EQ(original->owner_tdr_pa, tdr_one);
  }
  CHECK_OK(auditor.audit());
}

void test_promote_rejects_pending_child() {
  TdxMemoryAuditor auditor;
  setupPromotionRange(auditor, true);

  PromoteRequest request;
  request.tdr_pa = kPromoteTdrPa;
  request.gpa_base = kPromoteGpaBase;
  request.hpa_base = kPromoteHpaBase;
  CHECK_AUDIT_CODE(auditor.promotePages(request),
                   AuditCode::PromoteChildState);

  const SeptTree *sept = auditor.sept(kPromoteTdrPa);
  CHECK(sept != nullptr);
  const std::uint64_t pending_gpa =
      kPromoteGpaBase + 17U * kPageSize4K;
  const std::uint64_t pending_hpa =
      kPromoteHpaBase + 17U * kPageSize4K;
  const SeptEntry *pending = sept == nullptr ? nullptr
                                            : sept->find(pending_gpa, 4U);
  CHECK(pending != nullptr);
  if (pending != nullptr) {
    CHECK_EQ(pending->state, SeptState::PendingBlocked);
  }
  CHECK(auditor.pamt().find(pending_hpa, PageGranularity::Page4K) !=
        nullptr);
  CHECK(auditor.pamt().find(kPromoteHpaBase, PageGranularity::Page2M) ==
        nullptr);

  PromoteRequest misaligned = request;
  misaligned.gpa_base += kPageSize4K;
  CHECK_AUDIT_CODE(auditor.promotePages(misaligned),
                   AuditCode::PromoteAlignment);
  CHECK_OK(auditor.audit());
}

void test_promote_merges_512_contiguous_mapped_children() {
  TdxMemoryAuditor auditor;
  setupPromotionRange(auditor, false);

  PromoteRequest request;
  request.tdr_pa = kPromoteTdrPa;
  request.gpa_base = kPromoteGpaBase;
  request.hpa_base = kPromoteHpaBase;
  CHECK_OK(auditor.promotePages(request));

  const SeptTree *sept = auditor.sept(kPromoteTdrPa);
  CHECK(sept != nullptr);
  const SeptEntry *large =
      sept == nullptr ? nullptr
                      : sept->find(kPromoteGpaBase, 4U);
  CHECK(large != nullptr);
  if (large != nullptr) {
    CHECK_EQ(large->state, SeptState::Mapped);
    CHECK_EQ(large->granularity, PageGranularity::Page2M);
    CHECK_EQ(large->hpa, kPromoteHpaBase);
  }
  CHECK(sept->find(kPromoteGpaBase + kPageSize4K, 4U) == nullptr);
  CHECK_EQ(sept->entries().size(), static_cast<std::size_t>(1));

  CHECK(auditor.pamt().find(kPromoteHpaBase, PageGranularity::Page2M) !=
        nullptr);
  CHECK(auditor.pamt().find(kPromoteHpaBase + kPageSize4K,
                            PageGranularity::Page4K) == nullptr);
  CHECK_EQ(auditor.pamt().entries().size(), static_cast<std::size_t>(2));
  CHECK_OK(auditor.audit());
}

void test_shared_private_gpa_conflicts() {
  TdxMemoryAuditor auditor;
  constexpr std::uint64_t tdr = kTestTdrPa;
  constexpr std::uint64_t private_gpa = 0x00010000ULL;
  constexpr std::uint64_t private_hpa = 0x00600000ULL;

  CHECK_OK(auditor.registerTd(tdr));

  AugmentRequest private_augment;
  private_augment.tdr_pa = tdr;
  private_augment.gpa = private_gpa;
  private_augment.hpa = private_hpa;
  private_augment.accepted = true;
  CHECK_OK(auditor.augmentPage(private_augment));

  PamtEntry shared_nda;
  shared_nda.base_pa = 0x00700000ULL;
  shared_nda.granularity = PageGranularity::Page4K;
  shared_nda.type = PamtType::Nda;
  shared_nda.owner_tdr_pa = 0;
  CHECK_OK(auditor.addPamtEntry(shared_nda));

  SeptMappingRequest shared_alias;
  shared_alias.tdr_pa = tdr;
  shared_alias.gpa = kSharedGpaBit | private_gpa;
  shared_alias.hpa = 0x00700000ULL;
  shared_alias.privacy = PagePrivacy::Shared;
  shared_alias.state = SeptState::Mapped;
  CHECK_AUDIT_CODE(auditor.mapSept(shared_alias),
                   AuditCode::SeptAliasConflict);

  PamtEntry bit_mismatch_backing;
  bit_mismatch_backing.base_pa = 0x00800000ULL;
  bit_mismatch_backing.granularity = PageGranularity::Page4K;
  bit_mismatch_backing.type = PamtType::Reg;
  bit_mismatch_backing.owner_tdr_pa = tdr;
  CHECK_OK(auditor.addPamtEntry(bit_mismatch_backing));

  SeptMappingRequest shared_bit_on_private;
  shared_bit_on_private.tdr_pa = tdr;
  shared_bit_on_private.gpa = kSharedGpaBit | 0x00020000ULL;
  shared_bit_on_private.hpa = 0x00800000ULL;
  shared_bit_on_private.privacy = PagePrivacy::Private;
  CHECK_AUDIT_CODE(auditor.mapSept(shared_bit_on_private),
                   AuditCode::SeptSharedBitMismatch);

  SeptMappingRequest private_to_tdr;
  private_to_tdr.tdr_pa = tdr;
  private_to_tdr.gpa = 0x00030000ULL;
  private_to_tdr.hpa = tdr;
  private_to_tdr.privacy = PagePrivacy::Private;
  CHECK_AUDIT_CODE(auditor.mapSept(private_to_tdr),
                   AuditCode::SeptPrivacyMismatch);

  SeptMappingRequest shared_to_private_hpa;
  shared_to_private_hpa.tdr_pa = tdr;
  shared_to_private_hpa.gpa = kSharedGpaBit | 0x00040000ULL;
  shared_to_private_hpa.hpa = private_hpa;
  shared_to_private_hpa.privacy = PagePrivacy::Shared;
  CHECK_AUDIT_CODE(auditor.mapSept(shared_to_private_hpa),
                   AuditCode::SeptPrivacyMismatch);

  PamtEntry valid_shared_nda;
  valid_shared_nda.base_pa = 0x00900000ULL;
  valid_shared_nda.granularity = PageGranularity::Page4K;
  valid_shared_nda.type = PamtType::Nda;
  valid_shared_nda.owner_tdr_pa = 0;
  CHECK_OK(auditor.addPamtEntry(valid_shared_nda));

  SeptMappingRequest valid_shared;
  valid_shared.tdr_pa = tdr;
  valid_shared.gpa = kSharedGpaBit | 0x00050000ULL;
  valid_shared.hpa = 0x00900000ULL;
  valid_shared.privacy = PagePrivacy::Shared;
  CHECK_OK(auditor.mapSept(valid_shared));

  PamtEntry private_alias_backing;
  private_alias_backing.base_pa = 0x00A00000ULL;
  private_alias_backing.granularity = PageGranularity::Page4K;
  private_alias_backing.type = PamtType::Reg;
  private_alias_backing.owner_tdr_pa = tdr;
  CHECK_OK(auditor.addPamtEntry(private_alias_backing));

  SeptMappingRequest private_alias_of_shared;
  private_alias_of_shared.tdr_pa = tdr;
  private_alias_of_shared.gpa = 0x00050000ULL;
  private_alias_of_shared.hpa = 0x00A00000ULL;
  private_alias_of_shared.privacy = PagePrivacy::Private;
  CHECK_AUDIT_CODE(auditor.mapSept(private_alias_of_shared),
                   AuditCode::SeptAliasConflict);

  CHECK_OK(auditor.audit());
}

void test_demote_2m_into_512_four_k_pages() {
  TdxMemoryAuditor auditor;
  constexpr std::uint64_t tdr = kTestTdrPa;
  constexpr std::uint64_t gpa_base = 0x02000000ULL;
  constexpr std::uint64_t hpa_base = 0x0C000000ULL;

  CHECK_OK(auditor.registerTd(tdr));

  PamtEntry large_backing;
  large_backing.base_pa = hpa_base;
  large_backing.granularity = PageGranularity::Page2M;
  large_backing.type = PamtType::Reg;
  large_backing.owner_tdr_pa = tdr;
  CHECK_OK(auditor.addPamtEntry(large_backing));

  SeptMappingRequest large_mapping;
  large_mapping.tdr_pa = tdr;
  large_mapping.gpa = gpa_base;
  large_mapping.hpa = hpa_base;
  large_mapping.granularity = PageGranularity::Page2M;
  large_mapping.state = SeptState::Mapped;
  large_mapping.privacy = PagePrivacy::Private;
  CHECK_OK(auditor.mapSept(large_mapping));

  DemoteRequest demote;
  demote.tdr_pa = tdr;
  demote.gpa_base = gpa_base;
  demote.hpa_base = hpa_base;
  CHECK_OK(auditor.demotePage(demote));

  const SeptTree *sept = auditor.sept(tdr);
  CHECK(sept != nullptr);
  CHECK_EQ(sept->entries().size(), static_cast<std::size_t>(512));
  const SeptEntry *first_child = sept->find(gpa_base, 4U);
  CHECK(first_child != nullptr);
  if (first_child != nullptr) {
    CHECK_EQ(first_child->granularity, PageGranularity::Page4K);
    CHECK_EQ(first_child->state, SeptState::Mapped);
  }
  CHECK(auditor.pamt().find(hpa_base, PageGranularity::Page2M) == nullptr);
  CHECK(auditor.pamt().find(hpa_base + 17U * kPageSize4K,
                            PageGranularity::Page4K) != nullptr);
  CHECK_OK(auditor.audit());
}

void test_sept_levels_and_state_transitions() {
  SeptTree tree(kTestTdrPa);
  constexpr std::uint64_t gpa = 0x00006000ULL;
  constexpr std::uint64_t hpa = 0x00206000ULL;

  SeptEntry entry;
  entry.owner_tdr_pa = kTestTdrPa;
  entry.gpa = gpa;
  entry.hpa = hpa;
  entry.state = SeptState::Pending;
  entry.root_levels = 5U;
  CHECK_OK(tree.add(entry));
  CHECK_EQ(tree.find(gpa, 5U)->state, SeptState::Pending);
  CHECK_AUDIT_CODE(tree.transition(gpa, 5U, SeptState::Blocked),
                   AuditCode::SeptStateConflict);
  CHECK_OK(tree.transition(gpa, 5U, SeptState::PendingBlocked));
  CHECK_OK(tree.transition(gpa, 5U, SeptState::Pending));
  CHECK_OK(tree.transition(gpa, 5U, SeptState::Mapped));
  CHECK_AUDIT_CODE(tree.transition(gpa, 5U, SeptState::Pending),
                   AuditCode::SeptStateConflict);
  CHECK_OK(tree.transition(gpa, 5U, SeptState::Blocked));
  CHECK_OK(tree.transition(gpa, 5U, SeptState::Mapped));
  CHECK_OK(tree.remove(gpa, 5U));
  CHECK(tree.find(gpa, 5U) == nullptr);

  entry.root_levels = 6U;
  entry.state = SeptState::Mapped;
  CHECK_AUDIT_CODE(tree.add(entry), AuditCode::InvalidLevel);
}

} // namespace

int main() {
  test_pamt_three_level_tree_and_granularity_mutex();
  test_normal_aug_block_track_remove();
  test_all_active_vcpus_must_drain_epoch();
  test_remove_without_track_or_block_is_rejected();
  test_cross_td_pamt_alias_is_blocked();
  test_promote_rejects_pending_child();
  test_promote_merges_512_contiguous_mapped_children();
  test_shared_private_gpa_conflicts();
  test_demote_2m_into_512_four_k_pages();
  test_sept_levels_and_state_transitions();

  std::cout << "tdx_audit tests: " << g_check_count << " checks, "
            << g_failure_count << " failures\n";
  return g_failure_count == 0 ? 0 : 1;
}
