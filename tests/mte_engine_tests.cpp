#include "mte/mte_engine.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

namespace {

int failure_count = 0;
int check_count = 0;

void check(bool condition, const char* expression, const char* file, int line) {
  ++check_count;
  if (!condition) {
    ++failure_count;
    std::cerr << file << ':' << line << ": check failed: " << expression << '\n';
  }
}

#define CHECK(expression) check((expression), #expression, __FILE__, __LINE__)

bool has_code(const std::vector<mte::Diagnostic>& diagnostics, mte::DiagnosticCode code) {
  return std::any_of(diagnostics.begin(), diagnostics.end(),
                     [code](const mte::Diagnostic& diagnostic) {
                       return diagnostic.code == code;
                     });
}

void test_address_translation() {
  constexpr mte::Address base = 0x0000123456789ABCULL;
  constexpr mte::Tag tag = 0x0AU;
  const mte::Address tagged = (static_cast<mte::Address>(tag) << mte::kLogicalTagShift) | base;

  CHECK(mte::MteEngine::logical_tag(tagged) == tag);
  CHECK(mte::MteEngine::clear_logical_tag(tagged) == base);

  mte::MteEngine tbi_engine;
  CHECK(tbi_engine.untag(tagged) == base);
  CHECK(tbi_engine.make_tagged(base, tag) == tagged);

  mte::EngineConfig config;
  config.tbi_enabled = false;
  mte::MteEngine no_tbi_engine(config);
  CHECK(no_tbi_engine.untag(tagged) == tagged);
}

void test_basic_tag_check() {
  mte::MteEngine engine;
  constexpr mte::Address base = 0x0000000000010000ULL;
  const mte::HeapAllocationResult allocation = engine.allocate_heap_at(base, 32, 1);
  CHECK(allocation.ok);
  CHECK(engine.is_mapped(engine.make_tagged(base + 31U, 1)));

  const mte::AccessResult aligned = engine.write(engine.make_tagged(base, 1), 16);
  CHECK(aligned.outcome == mte::CheckOutcome::Passed);
  CHECK(aligned.accessed);
  CHECK(aligned.tag_checked);
  CHECK(!aligned.tag_violation);

  const mte::AccessResult wrong_tag = engine.read(engine.make_tagged(base, 2), 8);
  CHECK(wrong_tag.outcome == mte::CheckOutcome::SynchronousFault);
  CHECK(!wrong_tag.accessed);
  CHECK(wrong_tag.tag_violation);
  CHECK(has_code(wrong_tag.diagnostics, mte::DiagnosticCode::TagMismatch));
}

void test_unaligned_cross_granule_fault() {
  mte::MteEngine engine;
  constexpr mte::Address first = 0x0000000000020000ULL;
  constexpr mte::Address second = first + mte::kGranuleSize;
  CHECK(engine.allocate_heap_at(first, mte::kGranuleSize, 1).ok);
  CHECK(engine.allocate_heap_at(second, mte::kGranuleSize, 2).ok);

  const mte::AccessResult result =
      engine.read(engine.make_tagged(first + 12U, 1), 8U);
  CHECK(result.outcome == mte::CheckOutcome::SynchronousFault);
  CHECK(!result.accessed);
  CHECK(has_code(result.diagnostics, mte::DiagnosticCode::HeapOverflow));
  CHECK(has_code(result.diagnostics, mte::DiagnosticCode::TagMismatch));
}

void test_single_byte_heap_overflow() {
  mte::MteEngine engine;
  constexpr mte::Address first = 0x0000000000030000ULL;
  constexpr mte::Address second = first + mte::kGranuleSize;
  const mte::HeapAllocationResult small = engine.allocate_heap_at(first, 8, 1);
  CHECK(small.ok);
  CHECK(engine.allocate_heap_at(second, 8, 2).ok);

  const mte::AccessResult result =
      engine.write(engine.make_tagged(first + small.size, 1), 1);
  CHECK(result.outcome == mte::CheckOutcome::SynchronousFault);
  CHECK(has_code(result.diagnostics, mte::DiagnosticCode::HeapOverflow));
}

void test_negative_offset_underflow() {
  mte::MteEngine engine;
  constexpr mte::Address base = 0x0000000000040000ULL;
  const mte::HeapAllocationResult allocation = engine.allocate_heap_at(base, 32, 3);
  CHECK(allocation.ok);

  const mte::AccessResult result = engine.read_heap(allocation.id, -1, 1, 3);
  CHECK(result.outcome == mte::CheckOutcome::SynchronousFault);
  CHECK(has_code(result.diagnostics, mte::DiagnosticCode::HeapUnderflow));
  CHECK(has_code(result.diagnostics, mte::DiagnosticCode::UnmappedMemory));
}

void test_uaf_and_silent_window() {
  mte::MteEngine engine;
  constexpr mte::Address base = 0x0000000000050000ULL;
  const mte::HeapAllocationResult allocation = engine.allocate_heap_at(base, 32, 3);
  CHECK(allocation.ok);

  const mte::FreeResult freed = engine.free_heap(allocation.id);
  CHECK(freed.ok);
  CHECK(freed.silent_uaf_window);
  CHECK(has_code(freed.diagnostics, mte::DiagnosticCode::SilentUseAfterFreeWindow));

  const mte::AccessResult use = engine.read(engine.make_tagged(base, 3), 8);
  CHECK(use.outcome == mte::CheckOutcome::SynchronousFault);
  CHECK(has_code(use.diagnostics, mte::DiagnosticCode::UseAfterFree));
  CHECK(has_code(use.diagnostics, mte::DiagnosticCode::SilentUseAfterFreeWindow));
}

void test_rotated_free_still_detects_uaf() {
  mte::MteEngine engine;
  constexpr mte::Address base = 0x0000000000051000ULL;
  const mte::HeapAllocationResult allocation = engine.allocate_heap_at(base, 32, 4);
  CHECK(allocation.ok);

  mte::FreeOptions options;
  options.rotate_tag = true;
  options.rotation_tag = 6;
  const mte::FreeResult freed = engine.free_heap(allocation.id, options);
  CHECK(freed.ok);
  CHECK(freed.tag_rotated);
  CHECK(!freed.silent_uaf_window);
  CHECK(engine.allocation_tag_at(base) == 6);

  const mte::AccessResult use = engine.read(engine.make_tagged(base, 4), 8);
  CHECK(use.outcome == mte::CheckOutcome::SynchronousFault);
  CHECK(has_code(use.diagnostics, mte::DiagnosticCode::UseAfterFree));
  CHECK(has_code(use.diagnostics, mte::DiagnosticCode::TagMismatch));
}

void test_stale_pointer_after_reuse() {
  mte::MteEngine engine;
  constexpr mte::Address base = 0x0000000000060000ULL;
  const mte::HeapAllocationResult old_object = engine.allocate_heap_at(base, 32, 3);
  CHECK(old_object.ok);
  CHECK(engine.free_heap(old_object.id).ok);

  const mte::HeapAllocationResult new_object = engine.allocate_heap_at(base, 32, 5);
  CHECK(new_object.ok);
  const mte::AccessResult stale = engine.read(engine.make_tagged(base, 3), 8);
  CHECK(stale.outcome == mte::CheckOutcome::SynchronousFault);
  CHECK(has_code(stale.diagnostics, mte::DiagnosticCode::StaleTagAfterReuse));
  CHECK(has_code(stale.diagnostics, mte::DiagnosticCode::TagMismatch));
}

void test_reuse_without_tag_rotation() {
  mte::MteEngine engine;
  constexpr mte::Address base = 0x0000000000061000ULL;
  const mte::HeapAllocationResult old_object = engine.allocate_heap_at(base, 32, 3);
  CHECK(old_object.ok);
  CHECK(engine.free_heap(old_object.id).ok);

  const mte::HeapAllocationResult new_object = engine.allocate_heap_at(base, 32, 3);
  CHECK(new_object.ok);
  CHECK(has_code(new_object.diagnostics, mte::DiagnosticCode::TagNotRotatedOnReuse));

  const mte::AccessResult stale = engine.read(engine.make_tagged(base, 3), 8);
  CHECK(stale.outcome == mte::CheckOutcome::Passed);
  CHECK(stale.tag_violation);
  CHECK(has_code(stale.diagnostics, mte::DiagnosticCode::StaleTagAfterReuse));
}

void test_heap_retag_lifecycle() {
  mte::MteEngine engine;
  constexpr mte::Address base = 0x0000000000070000ULL;
  const mte::HeapAllocationResult allocation = engine.allocate_heap_at(base, 32, 2);
  CHECK(allocation.ok);

  const mte::TagUpdateResult retagged = engine.retag_heap(allocation.id, 7);
  CHECK(retagged.ok);
  CHECK(engine.allocation_tag_at(base + 16U) == 7);

  const mte::AccessResult old_pointer = engine.read(engine.make_tagged(base, 2), 8);
  CHECK(old_pointer.outcome == mte::CheckOutcome::SynchronousFault);
  CHECK(has_code(old_pointer.diagnostics, mte::DiagnosticCode::TagMismatch));

  const mte::TagUpdateResult unchanged = engine.retag_heap(allocation.id, 7);
  CHECK(unchanged.ok);
  CHECK(has_code(unchanged.diagnostics, mte::DiagnosticCode::TagNotRotatedOnRetag));

  const mte::HeapAllocationResult resized = engine.reallocate_heap(allocation.id, 64, 8);
  CHECK(resized.ok);
  CHECK(resized.size == 64U);
  CHECK(engine.allocation_tag_at(base + 48U) == 8);
}

void test_stack_stg_st2g_and_clean_return() {
  mte::MteEngine engine;
  constexpr mte::Address base = 0x0000000000080000ULL;
  const mte::StackFrameResult frame = engine.push_stack_frame(base, 64, 4);
  CHECK(frame.ok);
  CHECK(engine.allocation_tag_at(base) == 4);

  const mte::TagUpdateResult stg_result = engine.stg(frame.id, 0, 5);
  CHECK(stg_result.ok);
  CHECK(engine.allocation_tag_at(base) == 5);

  const mte::TagUpdateResult unaligned_st2g_result = engine.st2g(frame.id, 15, 7);
  CHECK(unaligned_st2g_result.ok);
  CHECK(engine.allocation_tag_at(base) == 7);
  CHECK(engine.allocation_tag_at(base + 16U) == 7);

  const mte::TagUpdateResult st2g_result = engine.st2g(frame.id, 32, 6);
  CHECK(st2g_result.ok);
  CHECK(engine.allocation_tag_at(base + 32U) == 6);
  CHECK(engine.allocation_tag_at(base + 48U) == 6);

  const mte::TagUpdateResult clear_result = engine.clear_stack_tags(frame.id);
  CHECK(clear_result.ok);
  CHECK(engine.allocation_tag_at(base) == 0);

  const mte::StackReturnResult returned = engine.pop_stack_frame(frame.id);
  CHECK(returned.ok);
  CHECK(returned.clean);
  CHECK(!returned.collision_risk);
}

void test_stack_dirty_return_and_frame_collision() {
  mte::MteEngine engine;
  constexpr mte::Address base = 0x0000000000090000ULL;
  const mte::StackFrameResult frame = engine.push_stack_frame(base, 32, 4);
  CHECK(frame.ok);

  const mte::TagUpdateResult tagged_slot = engine.stg(frame.id, 0, 4);
  CHECK(tagged_slot.ok);
  const mte::StackReturnResult returned = engine.pop_stack_frame(frame.id);
  CHECK(returned.ok);
  CHECK(!returned.clean);
  CHECK(returned.collision_risk);
  CHECK(has_code(returned.diagnostics, mte::DiagnosticCode::StackSlotTagNotCleared));

  const mte::StackFrameResult next_frame = engine.push_stack_frame(base, 32, 4);
  CHECK(next_frame.ok);
  CHECK(next_frame.collision_risk);
  CHECK(has_code(next_frame.diagnostics, mte::DiagnosticCode::StackFrameTagCollision));

  const mte::AccessResult stale_stack_pointer =
      engine.read(engine.make_tagged(base, 4), 8);
  CHECK(stale_stack_pointer.outcome == mte::CheckOutcome::Passed);
  CHECK(stale_stack_pointer.tag_violation);
  CHECK(has_code(stale_stack_pointer.diagnostics, mte::DiagnosticCode::StackFrameTagCollision));
}

void test_stack_out_of_bounds() {
  mte::MteEngine engine;
  constexpr mte::Address base = 0x0000000000091000ULL;
  const mte::StackFrameResult frame = engine.push_stack_frame(base, 32, 4);
  CHECK(frame.ok);

  const mte::TagUpdateResult stg_result = engine.stg(frame.id, 48, 6);
  CHECK(!stg_result.ok);
  CHECK(has_code(stg_result.diagnostics, mte::DiagnosticCode::StackOutOfBounds));

  const mte::TagUpdateResult st2g_result = engine.st2g(frame.id, 16, 6);
  CHECK(!st2g_result.ok);
  CHECK(has_code(st2g_result.diagnostics, mte::DiagnosticCode::StackOutOfBounds));
}

void test_gcr_exclude_and_irg_addg() {
  mte::EngineConfig config;
  config.gcr_exclude = 0x0006;
  mte::MteEngine engine(config);
  CHECK(engine.allowed_tag_mask() == 0x09U);
  CHECK(engine.tag_is_excluded(1));
  CHECK(engine.tag_is_excluded(2));
  CHECK(!engine.tag_is_excluded(3));

  for (unsigned index = 0; index < 512U; ++index) {
    const mte::TagGenerationResult generated = engine.generate_random_tag();
    CHECK(generated.ok);
    CHECK(!generated.excluded);
    CHECK(generated.tag != 1);
    CHECK(generated.tag != 2);
  }

  const mte::TaggedAddressResult addg_excluded =
      engine.addg(0x00000000000A0000ULL, 32, 2);
  CHECK(addg_excluded.ok);
  CHECK(addg_excluded.excluded);
  CHECK(mte::MteEngine::logical_tag(addg_excluded.address) == 2);
  CHECK(has_code(addg_excluded.diagnostics, mte::DiagnosticCode::ExcludedTagSelected));

  const mte::TaggedAddressResult bad_addg =
      engine.addg(0x00000000000A0000ULL, 3, 3);
  CHECK(!bad_addg.ok);
  CHECK(has_code(bad_addg.diagnostics, mte::DiagnosticCode::InvalidAddgOffset));

  config.gcr_exclude = 0x000F;
  engine.set_config(config);
  const mte::TagGenerationResult none = engine.generate_random_tag();
  CHECK(!none.ok);
  CHECK(has_code(none.diagnostics, mte::DiagnosticCode::AllTagsExcluded));
  const mte::TaggedAddressResult no_irg = engine.irg(0x00000000000A0000ULL);
  CHECK(!no_irg.ok);
}

void test_tco_audit() {
  mte::EngineConfig config;
  config.tco_enabled = true;
  mte::MteEngine engine(config);
  CHECK(has_code(engine.diagnostics(), mte::DiagnosticCode::TcoEnabled));

  constexpr mte::Address base = 0x00000000000B0000ULL;
  CHECK(engine.allocate_heap_at(base, 32, 1).ok);
  const mte::AccessResult result = engine.read(engine.make_tagged(base, 2), 8);
  CHECK(result.outcome == mte::CheckOutcome::Bypassed);
  CHECK(result.accessed);
  CHECK(result.bypassed);
  CHECK(result.tag_violation);
  CHECK(has_code(result.diagnostics, mte::DiagnosticCode::TcoTagCheckBypassed));
}

void test_tcf0_modes() {
  constexpr mte::Address base = 0x00000000000C0000ULL;

  mte::EngineConfig disabled_config;
  disabled_config.tcf0 = mte::TagCheckMode::Disabled;
  mte::MteEngine disabled(disabled_config);
  CHECK(disabled.allocate_heap_at(base, 32, 1).ok);
  const mte::AccessResult disabled_result =
      disabled.read(disabled.make_tagged(base, 2), 8);
  CHECK(disabled_result.outcome == mte::CheckOutcome::Disabled);
  CHECK(disabled_result.accessed);
  CHECK(!disabled_result.tag_checked);
  CHECK(!disabled_result.tag_violation);

  mte::EngineConfig async_config;
  async_config.tcf0 = mte::TagCheckMode::Asynchronous;
  mte::MteEngine asynchronous(async_config);
  CHECK(asynchronous.allocate_heap_at(base + 0x1000U, 32, 1).ok);
  const mte::AccessResult async_result =
      asynchronous.read(asynchronous.make_tagged(base + 0x1000U, 2), 8);
  CHECK(async_result.outcome == mte::CheckOutcome::AsynchronousFault);
  CHECK(async_result.accessed);
  CHECK(async_result.deferred);
  CHECK(async_result.tag_violation);

  mte::EngineConfig asymmetric_config;
  asymmetric_config.tcf0 = mte::TagCheckMode::Asymmetric;
  mte::MteEngine asymmetric(asymmetric_config);
  CHECK(asymmetric.allocate_heap_at(base + 0x2000U, 32, 1).ok);
  const mte::AccessResult asym_read =
      asymmetric.read(asymmetric.make_tagged(base + 0x2000U, 2), 8);
  CHECK(asym_read.outcome == mte::CheckOutcome::SynchronousFault);
  const mte::AccessResult asym_write =
      asymmetric.write(asymmetric.make_tagged(base + 0x2000U, 2), 8);
  CHECK(asym_write.outcome == mte::CheckOutcome::AsynchronousFault);
}

void test_match_all_tag() {
  mte::MteEngine engine;
  constexpr mte::Address base = 0x00000000000D0000ULL;
  const mte::HeapAllocationResult allocation =
      engine.allocate_heap_at(base, mte::kGranuleSize, mte::kMatchAllTag);
  CHECK(allocation.ok);
  CHECK(has_code(allocation.diagnostics, mte::DiagnosticCode::MatchAllTagAssigned));

  const mte::AccessResult result =
      engine.read(engine.make_tagged(base, mte::kMatchAllTag), 8);
  CHECK(result.outcome == mte::CheckOutcome::Passed);
  CHECK(has_code(result.diagnostics, mte::DiagnosticCode::MatchAllMisuse));

  CHECK(engine.allocate_heap_at(base + 0x800U, mte::kGranuleSize, 1).ok);
  const mte::AccessResult unauthorized_any =
      engine.read(engine.make_tagged(base + 0x800U, mte::kMatchAllTag), 8);
  CHECK(unauthorized_any.outcome == mte::CheckOutcome::SynchronousFault);
  CHECK(has_code(unauthorized_any.diagnostics, mte::DiagnosticCode::MatchAllMisuse));
  CHECK(has_code(unauthorized_any.diagnostics, mte::DiagnosticCode::TagMismatch));

  mte::EngineConfig config;
  config.allow_match_all = true;
  mte::MteEngine authorized(config);
  CHECK(authorized.allocate_heap_at(base + 0x1000U, mte::kGranuleSize, mte::kMatchAllTag).ok);
  CHECK(authorized.diagnostics().empty());
  const mte::AccessResult allowed =
      authorized.read(authorized.make_tagged(base + 0x1000U, mte::kMatchAllTag), 8);
  CHECK(allowed.outcome == mte::CheckOutcome::Bypassed);
  CHECK(allowed.match_all);
  CHECK(!has_code(allowed.diagnostics, mte::DiagnosticCode::MatchAllMisuse));

  CHECK(authorized.allocate_heap_at(base + 0x2000U, mte::kGranuleSize, 1).ok);
  const mte::AccessResult match_all_bypass =
      authorized.read(authorized.make_tagged(base + 0x2000U, mte::kMatchAllTag), 8);
  CHECK(match_all_bypass.outcome == mte::CheckOutcome::Bypassed);
  CHECK(match_all_bypass.match_all);
  CHECK(match_all_bypass.bypassed);
  CHECK(!match_all_bypass.tag_checked);
  CHECK(!has_code(match_all_bypass.diagnostics, mte::DiagnosticCode::TagMismatch));
}

void test_copy_cross_granule() {
  mte::MteEngine engine;
  constexpr mte::Address source_base = 0x00000000000E0000ULL;
  constexpr mte::Address destination_base = 0x00000000000F0000ULL;
  CHECK(engine.allocate_heap_at(source_base, mte::kGranuleSize, 1).ok);
  CHECK(engine.allocate_heap_at(source_base + mte::kGranuleSize, mte::kGranuleSize, 2).ok);
  CHECK(engine.allocate_heap_at(destination_base, mte::kGranuleSize, 3).ok);
  CHECK(engine.allocate_heap_at(destination_base + mte::kGranuleSize, mte::kGranuleSize, 4).ok);

  const mte::AccessResult result =
      engine.copy(engine.make_tagged(destination_base + 12U, 3),
                  engine.make_tagged(source_base + 12U, 1), 8U);
  CHECK(result.outcome == mte::CheckOutcome::SynchronousFault);
  CHECK(!result.accessed);
  CHECK(has_code(result.diagnostics, mte::DiagnosticCode::HeapOverflow));
  CHECK(has_code(result.diagnostics, mte::DiagnosticCode::TagMismatch));
}

void test_diagnostics_log_and_clear() {
  mte::MteEngine engine;
  CHECK(engine.diagnostics().empty());
  CHECK(engine.allocate_heap_at(0x0000000000100000ULL, 32, 1).ok);
  CHECK(engine.read(engine.make_tagged(0x0000000000100000ULL, 2), 8).tag_violation);
  CHECK(!engine.diagnostics().empty());
  engine.clear_diagnostics();
  CHECK(engine.diagnostics().empty());
}

}  // namespace

int main() {
  test_address_translation();
  test_basic_tag_check();
  test_unaligned_cross_granule_fault();
  test_single_byte_heap_overflow();
  test_negative_offset_underflow();
  test_uaf_and_silent_window();
  test_rotated_free_still_detects_uaf();
  test_stale_pointer_after_reuse();
  test_reuse_without_tag_rotation();
  test_heap_retag_lifecycle();
  test_stack_stg_st2g_and_clean_return();
  test_stack_dirty_return_and_frame_collision();
  test_stack_out_of_bounds();
  test_gcr_exclude_and_irg_addg();
  test_tco_audit();
  test_tcf0_modes();
  test_match_all_tag();
  test_copy_cross_granule();
  test_diagnostics_log_and_clear();

  if (failure_count != 0) {
    std::cerr << failure_count << " of " << check_count << " checks failed\n";
    return 1;
  }
  std::cout << "All " << check_count << " MTE engine checks passed\n";
  return 0;
}
