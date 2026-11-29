#include "f2fs/engine.hpp"

#include <array>
#include <cstdint>
#include <cstdio>
#include <random>
#include <set>
#include <vector>

namespace {

int g_checks = 0;
int g_failures = 0;

void check_impl(bool condition, const char* expression, const char* file, int line) {
  ++g_checks;
  if (!condition) {
    ++g_failures;
    std::fprintf(stderr, "  FAIL %s:%d: %s\n", file, line, expression);
  }
}

#define CHECK(expression) check_impl(static_cast<bool>(expression), #expression, __FILE__, __LINE__)

f2fs::Config make_config(std::uint32_t segments, std::uint32_t threshold, bool gc = true) {
  f2fs::Config config;
  config.segment_count = segments;
  config.max_nids = 16384U;
  config.lfs_free_segment_threshold = threshold;
  config.enable_foreground_gc = gc;
  return config;
}

void write_many(f2fs::Engine& engine, std::uint32_t first_nid, std::uint32_t count,
                f2fs::StreamId stream) {
  for (std::uint32_t i = 0U; i < count; ++i) {
    const auto result = engine.write_block(static_cast<f2fs::nid_t>(first_nid + i), 0U, stream,
                                           0xA000ULL + static_cast<std::uint64_t>(i));
    CHECK(result.status == f2fs::Status::Ok);
  }
}

void test_lfs_and_tables() {
  f2fs::Engine engine(make_config(8U, 2U));
  CHECK(engine.segment_count() == 8U);
  CHECK(engine.total_blocks() == 8U * 512U);
  CHECK(engine.free_segment_count() == 8U);

  const auto first = engine.write_block(1U, 0U, f2fs::StreamId::HotData, 0x1111ULL);
  CHECK(first.status == f2fs::Status::Ok);
  CHECK(first.blkaddr == 0U);
  CHECK(first.segno == 0U);
  CHECK(first.offset == 0U);

  const auto second = engine.write_block(2U, 5U, f2fs::StreamId::HotData, 0x2222ULL);
  CHECK(second.status == f2fs::Status::Ok);
  CHECK(second.blkaddr == 1U);
  CHECK(second.offset == 1U);
  CHECK(engine.stats().lfs_allocations == 1U);

  const auto nat = engine.nat_entry(2U);
  CHECK(nat.has_value());
  CHECK(nat->valid);
  CHECK(nat->blkaddr == 1U);
  CHECK(nat->version == 1U);

  const auto ssa = engine.ssa_entry(1U);
  CHECK(ssa.has_value());
  CHECK(ssa->valid);
  CHECK(ssa->nid == 2U);
  CHECK(ssa->ofs_in_node == 5U);

  const auto info = engine.segment_info(0U);
  CHECK(info.has_value());
  CHECK(info->vblocks == 2U);
  CHECK(info->is_current);
  CHECK(!info->is_free_safe);
  CHECK(!engine.is_block_free_for_allocation(0U));

  const auto report = engine.verify_consistency();
  CHECK(report.ok);
  CHECK(report.detail.empty());

  const auto cur_map = engine.cur_valid_map(0U);
  CHECK(cur_map.has_value());
  CHECK(cur_map->test(0U));
  CHECK(cur_map->test(1U));
  const auto ckpt_map = engine.ckpt_valid_map(0U);
  CHECK(ckpt_map.has_value());
  CHECK(ckpt_map->none());
}

void test_checkpoint_protected_bitmap() {
  f2fs::Engine engine(make_config(8U, 7U, false));

  const auto original = engine.write_block(1U, 0U, f2fs::StreamId::HotData, 0xAAAAULL);
  CHECK(original.status == f2fs::Status::Ok);
  CHECK(engine.checkpoint() == f2fs::Status::Ok);

  const auto overwrite = engine.write_block(1U, 0U, f2fs::StreamId::HotData, 0xBBBBULL);
  CHECK(overwrite.status == f2fs::Status::Ok);
  CHECK(overwrite.blkaddr == 1U);
  CHECK(!engine.is_block_valid(0U));
  CHECK(!engine.is_block_free_for_allocation(0U));
  CHECK(engine.block_payload(0U) == 0xAAAAULL);

  for (std::uint32_t i = 0U; i < 510U; ++i) {
    const auto result = engine.write_block(static_cast<f2fs::nid_t>(100U + i), 0U,
                                           f2fs::StreamId::HotData,
                                           0x1000ULL + static_cast<std::uint64_t>(i));
    CHECK(result.status == f2fs::Status::Ok);
    CHECK(result.blkaddr == 2U + i);
  }
  CHECK(engine.close_stream(f2fs::StreamId::HotData) == f2fs::Status::Ok);

  const auto full = engine.segment_info(0U);
  CHECK(full.has_value());
  CHECK(full->vblocks == 511U);
  CHECK(full->ckpt_vblocks == 1U);
  CHECK(!full->is_current);

  const std::uint64_t skips = engine.stats().ssr_protected_skips;
  const auto blocked = engine.write_block(2000U, 0U, f2fs::StreamId::ColdData, 0xDEADULL);
  CHECK(blocked.status == f2fs::Status::NoSpace);
  CHECK(engine.stats().ssr_protected_skips > skips);
  CHECK(!engine.is_block_valid(0U));
  CHECK(engine.block_payload(0U) == 0xAAAAULL);

  CHECK(engine.checkpoint() == f2fs::Status::Ok);
  CHECK(engine.is_block_free_for_allocation(0U));

  const auto reused = engine.write_block(2000U, 0U, f2fs::StreamId::ColdData, 0xDEADULL);
  CHECK(reused.status == f2fs::Status::Ok);
  CHECK(reused.blkaddr == 0U);
  CHECK(engine.block_payload(0U) == 0xDEADULL);
  CHECK(engine.stats().ssr_allocations >= 1U);

  const auto report = engine.verify_consistency();
  CHECK(report.ok);
}

void test_ssr_hole_reuse() {
  f2fs::Engine engine(make_config(4U, 3U, false));
  CHECK(engine.write_block(1U, 0U, f2fs::StreamId::HotData, 0x01ULL).status ==
        f2fs::Status::Ok);
  CHECK(engine.write_block(2U, 0U, f2fs::StreamId::HotData, 0x02ULL).status ==
        f2fs::Status::Ok);
  CHECK(engine.checkpoint() == f2fs::Status::Ok);
  CHECK(engine.free_nid(1U) == f2fs::Status::Ok);
  CHECK(engine.checkpoint() == f2fs::Status::Ok);
  CHECK(engine.close_stream(f2fs::StreamId::HotData) == f2fs::Status::Ok);

  const auto partial = engine.segment_info(0U);
  CHECK(partial.has_value());
  CHECK(partial->vblocks == 1U);
  CHECK(!partial->is_free_safe);
  CHECK(engine.free_segment_count() == 3U);

  const auto result = engine.write_block(3U, 0U, f2fs::StreamId::ColdData, 0xC0DEULL);
  CHECK(result.status == f2fs::Status::Ok);
  CHECK(result.segno == 0U);
  CHECK(result.offset == 0U);
  CHECK(engine.stats().ssr_allocations >= 1U);
  CHECK(engine.is_block_valid(0U));

  const auto nat = engine.nat_entry(3U);
  CHECK(nat.has_value());
  CHECK(nat->blkaddr == 0U);
  const auto ssa = engine.ssa_entry(0U);
  CHECK(ssa.has_value());
  CHECK(ssa->nid == 3U);

  CHECK(engine.verify_consistency().ok);
}

void test_ssr_skips_protected_hole() {
  f2fs::Engine engine(make_config(4U, 3U, false));
  CHECK(engine.write_block(1U, 0U, f2fs::StreamId::HotData, 0x01ULL).status ==
        f2fs::Status::Ok);
  CHECK(engine.write_block(2U, 0U, f2fs::StreamId::HotData, 0x02ULL).status ==
        f2fs::Status::Ok);
  CHECK(engine.free_nid(2U) == f2fs::Status::Ok);
  CHECK(engine.write_block(3U, 0U, f2fs::StreamId::HotData, 0x03ULL).status ==
        f2fs::Status::Ok);
  CHECK(engine.checkpoint() == f2fs::Status::Ok);
  CHECK(engine.free_nid(1U) == f2fs::Status::Ok);
  CHECK(engine.close_stream(f2fs::StreamId::HotData) == f2fs::Status::Ok);

  const auto partial = engine.segment_info(0U);
  CHECK(partial.has_value());
  CHECK(partial->vblocks == 1U);
  CHECK(partial->ckpt_vblocks == 2U);
  CHECK(!engine.is_block_free_for_allocation(0U));
  CHECK(engine.is_block_free_for_allocation(1U));

  const std::uint64_t skips = engine.stats().ssr_protected_skips;
  const auto result = engine.write_block(4U, 0U, f2fs::StreamId::ColdData, 0x04ULL);
  CHECK(result.status == f2fs::Status::Ok);
  CHECK(result.segno == 0U);
  CHECK(result.offset == 1U);
  CHECK(engine.stats().ssr_protected_skips > skips);
  CHECK(!engine.is_block_valid(0U));
  CHECK(engine.is_block_valid(1U));
  CHECK(engine.is_block_valid(2U));
  CHECK(engine.verify_consistency().ok);
}

void test_empty_segment_protected_until_checkpoint() {
  f2fs::Engine engine(make_config(4U, 2U, false));
  CHECK(engine.write_block(1U, 0U, f2fs::StreamId::HotData, 0x01ULL).status ==
        f2fs::Status::Ok);
  CHECK(engine.checkpoint() == f2fs::Status::Ok);
  CHECK(engine.free_nid(1U) == f2fs::Status::Ok);
  CHECK(engine.close_stream(f2fs::StreamId::HotData) == f2fs::Status::Ok);

  const auto empty = engine.segment_info(0U);
  CHECK(empty.has_value());
  CHECK(empty->vblocks == 0U);
  CHECK(empty->ckpt_vblocks == 1U);
  CHECK(!empty->is_free_safe);
  CHECK(engine.free_segment_count() == 3U);
  CHECK(!engine.is_block_free_for_allocation(0U));

  const auto result = engine.write_block(2U, 0U, f2fs::StreamId::ColdData, 0x02ULL);
  CHECK(result.status == f2fs::Status::Ok);
  CHECK(result.segno == 1U);

  CHECK(engine.checkpoint() == f2fs::Status::Ok);
  CHECK(engine.is_block_free_for_allocation(0U));
  CHECK(engine.verify_consistency().ok);
}

void test_ssr_temperature_preference() {
  f2fs::Engine engine(make_config(4U, 2U, false));
  CHECK(engine.write_block(1U, 0U, f2fs::StreamId::HotData, 0x01ULL).status ==
        f2fs::Status::Ok);
  CHECK(engine.write_block(2U, 0U, f2fs::StreamId::HotData, 0x02ULL).status ==
        f2fs::Status::Ok);
  CHECK(engine.checkpoint() == f2fs::Status::Ok);
  CHECK(engine.close_stream(f2fs::StreamId::HotData) == f2fs::Status::Ok);

  CHECK(engine.write_block(3U, 0U, f2fs::StreamId::ColdData, 0x03ULL).status ==
        f2fs::Status::Ok);
  CHECK(engine.write_block(4U, 0U, f2fs::StreamId::ColdData, 0x04ULL).status ==
        f2fs::Status::Ok);
  CHECK(engine.checkpoint() == f2fs::Status::Ok);
  CHECK(engine.close_stream(f2fs::StreamId::ColdData) == f2fs::Status::Ok);

  CHECK(engine.free_nid(1U) == f2fs::Status::Ok);
  CHECK(engine.free_nid(3U) == f2fs::Status::Ok);
  CHECK(engine.checkpoint() == f2fs::Status::Ok);
  CHECK(engine.free_segment_count() == 2U);

  const auto hot = engine.write_block(5U, 0U, f2fs::StreamId::HotData, 0x05ULL);
  CHECK(hot.status == f2fs::Status::Ok);
  CHECK(hot.segno == 0U);
  CHECK(hot.offset == 0U);
  CHECK(engine.close_stream(f2fs::StreamId::HotData) == f2fs::Status::Ok);

  const auto cold = engine.write_block(6U, 0U, f2fs::StreamId::ColdData, 0x06ULL);
  CHECK(cold.status == f2fs::Status::Ok);
  CHECK(cold.segno == 1U);
  CHECK(cold.offset == 0U);

  CHECK(engine.verify_consistency().ok);
}

void test_gc_victim_selection() {
  f2fs::Engine engine(make_config(24U, 1U, false));

  write_many(engine, 1U, 250U, f2fs::StreamId::HotData);
  CHECK(engine.close_stream(f2fs::StreamId::HotData) == f2fs::Status::Ok);
  CHECK(engine.checkpoint() == f2fs::Status::Ok);

  write_many(engine, 1000U, 240U, f2fs::StreamId::WarmData);
  CHECK(engine.close_stream(f2fs::StreamId::WarmData) == f2fs::Status::Ok);
  CHECK(engine.checkpoint() == f2fs::Status::Ok);

  write_many(engine, 2000U, 260U, f2fs::StreamId::ColdData);
  CHECK(engine.close_stream(f2fs::StreamId::ColdData) == f2fs::Status::Ok);
  CHECK(engine.checkpoint() == f2fs::Status::Ok);

  CHECK(engine.segment_info(0U)->vblocks == 250U);
  CHECK(engine.segment_info(1U)->vblocks == 240U);
  CHECK(engine.segment_info(2U)->vblocks == 260U);

  f2fs::segno_t greedy = f2fs::kInvalidSegno;
  f2fs::segno_t cost_benefit = f2fs::kInvalidSegno;
  CHECK(engine.select_gc_victim(f2fs::GcPolicy::Greedy, &greedy) == f2fs::Status::Ok);
  CHECK(engine.select_gc_victim(f2fs::GcPolicy::CostBenefit, &cost_benefit) ==
        f2fs::Status::Ok);
  CHECK(greedy == 1U);
  CHECK(cost_benefit == 0U);
  CHECK(engine.gc_score(0U, f2fs::GcPolicy::CostBenefit) >
        engine.gc_score(1U, f2fs::GcPolicy::CostBenefit));
  CHECK(engine.gc_score(1U, f2fs::GcPolicy::Greedy) >
        engine.gc_score(0U, f2fs::GcPolicy::Greedy));
  CHECK(engine.gc_score(0U, f2fs::GcPolicy::Greedy) < 0.0);

  CHECK(engine.verify_consistency().ok);
}

void test_gc_migration_and_protection() {
  f2fs::Engine engine(make_config(8U, 1U, false));
  for (std::uint32_t i = 0U; i < 40U; ++i) {
    const auto result = engine.write_block(
        static_cast<f2fs::nid_t>(1U + i), static_cast<std::uint16_t>((i * 7U) % 512U),
        f2fs::StreamId::HotData, 0xA000ULL + static_cast<std::uint64_t>(i));
    CHECK(result.status == f2fs::Status::Ok);
  }
  CHECK(engine.checkpoint() == f2fs::Status::Ok);

  const auto blocked = engine.run_gc(f2fs::GcPolicy::Greedy);
  CHECK(blocked.status == f2fs::Status::NoVictim);
  CHECK(engine.close_stream(f2fs::StreamId::HotData) == f2fs::Status::Ok);

  std::array<std::uint64_t, 40U> payloads{};
  for (std::uint32_t i = 0U; i < 40U; ++i) {
    const auto payload = engine.block_payload(i);
    CHECK(payload.has_value());
    payloads[i] = payload.value_or(0U);
  }

  const auto gc = engine.run_gc(f2fs::GcPolicy::Greedy);
  CHECK(gc.status == f2fs::Status::Ok);
  CHECK(gc.victim == 0U);
  CHECK(gc.target == 1U);
  CHECK(gc.migrated == 40U);
  CHECK(engine.stats().gc_runs == 1U);
  CHECK(engine.stats().gc_migrated_blocks == 40U);

  const auto source = engine.segment_info(0U);
  CHECK(source.has_value());
  CHECK(source->vblocks == 0U);
  CHECK(source->ckpt_vblocks == 40U);
  CHECK(!source->is_free_safe);
  CHECK(!engine.is_block_free_for_allocation(0U));

  const auto target = engine.segment_info(1U);
  CHECK(target.has_value());
  CHECK(target->vblocks == 40U);
  CHECK(target->kind == f2fs::StreamKind::Data);

  for (std::uint32_t i = 0U; i < 40U; ++i) {
    CHECK(!engine.is_block_valid(i));
    CHECK(engine.is_block_valid(512U + i));
    const auto nat = engine.nat_entry(1U + i);
    CHECK(nat.has_value());
    CHECK(nat->valid);
    CHECK(nat->blkaddr == 512U + i);
    CHECK(engine.block_payload(nat->blkaddr) == payloads[i]);
    const auto ssa = engine.ssa_entry(nat->blkaddr);
    CHECK(ssa.has_value());
    CHECK(ssa->valid);
    CHECK(ssa->nid == 1U + i);
    CHECK(ssa->ofs_in_node == static_cast<std::uint16_t>((i * 7U) % 512U));
  }

  CHECK(engine.verify_consistency().ok);
  CHECK(engine.checkpoint() == f2fs::Status::Ok);
  CHECK(engine.is_block_free_for_allocation(0U));
  CHECK(engine.verify_consistency().ok);
}

void test_gc_excludes_active_streams() {
  f2fs::Engine engine(make_config(16U, 2U, false));
  for (std::uint32_t i = 0U; i < 6U; ++i) {
    const auto stream = static_cast<f2fs::StreamId>(static_cast<std::uint8_t>(i));
    const auto result =
        engine.write_block(static_cast<f2fs::nid_t>(100U + i), 0U, stream, 0x7000ULL + i);
    CHECK(result.status == f2fs::Status::Ok);
  }
  CHECK(engine.checkpoint() == f2fs::Status::Ok);

  const auto blocked = engine.run_gc(f2fs::GcPolicy::Greedy);
  CHECK(blocked.status == f2fs::Status::NoVictim);

  CHECK(engine.close_stream(f2fs::StreamId::HotData) == f2fs::Status::Ok);
  const auto gc = engine.run_gc(f2fs::GcPolicy::Greedy);
  CHECK(gc.status == f2fs::Status::Ok);
  CHECK(gc.victim == 0U);
  CHECK(gc.target == 6U);
  CHECK(gc.migrated == 1U);
  CHECK(engine.verify_consistency().ok);
}

void test_checkpoint_rollback() {
  f2fs::Engine engine(make_config(8U, 2U));
  CHECK(engine.write_block(1U, 0U, f2fs::StreamId::HotData, 0xAAAAULL).status ==
        f2fs::Status::Ok);
  CHECK(engine.checkpoint() == f2fs::Status::Ok);

  CHECK(engine.write_block(1U, 0U, f2fs::StreamId::HotData, 0xBBBBULL).status ==
        f2fs::Status::Ok);
  CHECK(engine.write_block(2U, 0U, f2fs::StreamId::HotData, 0xCCCCULL).status ==
        f2fs::Status::Ok);
  CHECK(engine.nat_entry(1U)->blkaddr == 1U);

  CHECK(engine.recover() == f2fs::Status::Ok);
  const auto nat = engine.nat_entry(1U);
  CHECK(nat.has_value());
  CHECK(nat->blkaddr == 0U);
  CHECK(engine.read_payload(1U) == 0xAAAAULL);
  CHECK(!engine.nat_entry(2U)->valid);
  CHECK(engine.is_block_valid(0U));
  CHECK(!engine.is_block_valid(1U));
  CHECK(!engine.is_block_valid(2U));
  CHECK(!engine.block_payload(1U).has_value());
  CHECK(engine.segment_info(0U)->vblocks == 1U);
  CHECK(engine.stream_info(f2fs::StreamId::HotData).active);
  CHECK(engine.stream_info(f2fs::StreamId::HotData).next_offset == 1U);
  CHECK(engine.verify_consistency().ok);

  const auto after = engine.write_block(3U, 0U, f2fs::StreamId::HotData, 0xDDDDULL);
  CHECK(after.status == f2fs::Status::Ok);
  CHECK(after.blkaddr == 1U);

  CHECK(engine.checkpoint() == f2fs::Status::Ok);
  const auto later = engine.write_block(4U, 0U, f2fs::StreamId::HotData, 0xEEEEULL);
  CHECK(later.status == f2fs::Status::Ok);
  CHECK(later.blkaddr == 2U);
  CHECK(engine.recover() == f2fs::Status::Ok);
  CHECK(engine.nat_entry(3U)->blkaddr == 1U);
  CHECK(engine.read_payload(3U) == 0xDDDDULL);
  CHECK(!engine.nat_entry(4U)->valid);
  CHECK(!engine.is_block_valid(2U));
  CHECK(engine.verify_consistency().ok);
}

void test_recover_before_first_checkpoint() {
  f2fs::Engine engine(make_config(8U, 2U));
  CHECK(engine.stats().checkpoints == 0U);
  CHECK(engine.write_block(1U, 0U, f2fs::StreamId::HotData, 0x01ULL).status ==
        f2fs::Status::Ok);
  CHECK(engine.write_block(2U, 0U, f2fs::StreamId::HotData, 0x02ULL).status ==
        f2fs::Status::Ok);
  CHECK(engine.recover() == f2fs::Status::Ok);
  CHECK(!engine.nat_entry(1U)->valid);
  CHECK(!engine.nat_entry(2U)->valid);
  CHECK(!engine.is_block_valid(0U));
  CHECK(!engine.is_block_valid(1U));
  CHECK(engine.free_segment_count() == 8U);
  CHECK(engine.epoch() == 0U);
  CHECK(engine.verify_consistency().ok);
}

void test_recover_rolls_back_gc() {
  f2fs::Engine engine(make_config(8U, 1U, false));
  write_many(engine, 1U, 20U, f2fs::StreamId::HotData);
  CHECK(engine.checkpoint() == f2fs::Status::Ok);
  CHECK(engine.close_stream(f2fs::StreamId::HotData) == f2fs::Status::Ok);

  const auto gc = engine.run_gc(f2fs::GcPolicy::Greedy);
  CHECK(gc.status == f2fs::Status::Ok);
  CHECK(engine.nat_entry(1U)->blkaddr == 512U);

  CHECK(engine.recover() == f2fs::Status::Ok);
  CHECK(engine.nat_entry(1U)->blkaddr == 0U);
  CHECK(engine.is_block_valid(0U));
  CHECK(engine.segment_info(0U)->vblocks == 20U);
  CHECK(engine.segment_info(1U)->vblocks == 0U);
  CHECK(engine.verify_consistency().ok);

  CHECK(engine.close_stream(f2fs::StreamId::HotData) == f2fs::Status::Ok);
  const auto committed_gc = engine.run_gc(f2fs::GcPolicy::Greedy);
  CHECK(committed_gc.status == f2fs::Status::Ok);
  CHECK(engine.checkpoint() == f2fs::Status::Ok);
  CHECK(engine.nat_entry(1U)->blkaddr == 512U);
  CHECK(engine.recover() == f2fs::Status::Ok);
  CHECK(engine.nat_entry(1U)->blkaddr == 512U);
  CHECK(engine.is_block_valid(512U));
  CHECK(engine.verify_consistency().ok);
}

void test_six_streams() {
  f2fs::Engine engine(make_config(16U, 2U));
  std::set<f2fs::segno_t> segments;
  std::array<f2fs::segno_t, 6U> bound{};

  for (std::uint32_t i = 0U; i < 6U; ++i) {
    const auto stream = static_cast<f2fs::StreamId>(static_cast<std::uint8_t>(i));
    const auto result =
        engine.write_block(static_cast<f2fs::nid_t>(100U + i), 0U, stream, 0x4000ULL + i);
    CHECK(result.status == f2fs::Status::Ok);
    CHECK(result.offset == 0U);
    bound[i] = result.segno;
    segments.insert(result.segno);
    const auto info = engine.stream_info(stream);
    CHECK(info.active);
    CHECK(info.segno == result.segno);
    CHECK(info.next_offset == 1U);
  }
  CHECK(segments.size() == 6U);
  CHECK(engine.stats().lfs_allocations == 6U);

  for (std::uint32_t i = 0U; i < 6U; ++i) {
    const auto stream = static_cast<f2fs::StreamId>(static_cast<std::uint8_t>(i));
    const auto result =
        engine.write_block(static_cast<f2fs::nid_t>(200U + i), 0U, stream, 0x5000ULL + i);
    CHECK(result.status == f2fs::Status::Ok);
    CHECK(result.segno == bound[i]);
    CHECK(result.offset == 1U);
  }

  CHECK(engine.segment_info(bound[0])->kind == f2fs::StreamKind::Data);
  CHECK(engine.segment_info(bound[3])->kind == f2fs::StreamKind::Node);
  CHECK(engine.segment_info(bound[0])->temperature == f2fs::Temperature::Hot);
  CHECK(engine.segment_info(bound[2])->temperature == f2fs::Temperature::Cold);
  CHECK(engine.verify_consistency().ok);
}

void test_foreground_gc() {
  f2fs::Engine engine(make_config(4U, 2U, true));
  write_many(engine, 1U, 512U, f2fs::StreamId::HotData);
  write_many(engine, 1000U, 512U, f2fs::StreamId::WarmData);
  CHECK(engine.checkpoint() == f2fs::Status::Ok);

  for (std::uint32_t nid = 1U; nid < 512U; ++nid) {
    CHECK(engine.free_nid(nid) == f2fs::Status::Ok);
  }
  CHECK(engine.close_stream(f2fs::StreamId::HotData) == f2fs::Status::Ok);
  CHECK(engine.close_stream(f2fs::StreamId::WarmData) == f2fs::Status::Ok);
  CHECK(engine.free_segment_count() == 2U);
  CHECK(engine.segment_info(0U)->vblocks == 1U);

  const auto result = engine.write_block(5000U, 0U, f2fs::StreamId::ColdData, 0xF00DULL);
  CHECK(result.status == f2fs::Status::Ok);
  CHECK(engine.stats().gc_runs == 1U);
  CHECK(engine.stats().gc_migrated_blocks == 1U);
  CHECK(result.segno == 0U);
  CHECK(result.offset == 0U);
  CHECK(engine.verify_consistency().ok);
}

void test_mixed_workload() {
  f2fs::Engine engine(make_config(48U, 3U));
  for (std::uint32_t step = 0U; step < 3000U; ++step) {
    const auto stream = static_cast<f2fs::StreamId>(static_cast<std::uint8_t>(step % 6U));
    const f2fs::nid_t nid =
        (step % 7U == 0U && step > 0U) ? static_cast<f2fs::nid_t>(step % 257U)
                                       : static_cast<f2fs::nid_t>(step + 1U);
    const auto result = engine.write_block(
        nid, static_cast<std::uint16_t>(step % 512U), stream,
        0x9E0000ULL + static_cast<std::uint64_t>(step));
    CHECK(result.status == f2fs::Status::Ok);

    if (step % 11U == 0U) {
      const auto freed = engine.free_nid(static_cast<f2fs::nid_t>((step * 3U) % 400U));
      CHECK(freed == f2fs::Status::Ok || freed == f2fs::Status::NotFound);
    }
    if (step % 137U == 0U) {
      CHECK(engine.checkpoint() == f2fs::Status::Ok);
      CHECK(engine.verify_consistency().ok);
    }
    if (step % 521U == 0U && step > 0U) {
      const auto policy =
          step % 2U == 0U ? f2fs::GcPolicy::Greedy : f2fs::GcPolicy::CostBenefit;
      const auto gc = engine.run_gc(policy);
      CHECK(gc.status == f2fs::Status::Ok || gc.status == f2fs::Status::NoVictim);
    }
  }
  CHECK(engine.checkpoint() == f2fs::Status::Ok);
  CHECK(engine.verify_consistency().ok);
}

void test_randomized_workload() {
  f2fs::Engine engine(make_config(64U, 4U, true));
  std::mt19937 rng(0xF2F5U);
  const auto next = [&rng](std::uint32_t bound) {
    return static_cast<std::uint32_t>(rng() % bound);
  };

  for (std::uint32_t step = 0U; step < 8000U; ++step) {
    const std::uint32_t op = next(100U);
    if (op < 55U) {
      const auto stream = static_cast<f2fs::StreamId>(static_cast<std::uint8_t>(next(6U)));
      const auto result =
          engine.write_block(static_cast<f2fs::nid_t>(next(8192U)),
                             static_cast<std::uint16_t>(next(512U)), stream,
                             0xCAFE0000ULL + static_cast<std::uint64_t>(step));
      CHECK(result.status == f2fs::Status::Ok);
    } else if (op < 70U) {
      const auto freed = engine.free_nid(static_cast<f2fs::nid_t>(next(8192U)));
      CHECK(freed == f2fs::Status::Ok || freed == f2fs::Status::NotFound);
    } else if (op < 78U) {
      CHECK(engine.checkpoint() == f2fs::Status::Ok);
    } else if (op < 83U) {
      const auto stream = static_cast<f2fs::StreamId>(static_cast<std::uint8_t>(next(6U)));
      CHECK(engine.close_stream(stream) == f2fs::Status::Ok);
    } else if (op < 91U) {
      const auto policy =
          next(2U) == 0U ? f2fs::GcPolicy::Greedy : f2fs::GcPolicy::CostBenefit;
      const auto gc = engine.run_gc(policy);
      CHECK(gc.status == f2fs::Status::Ok || gc.status == f2fs::Status::NoVictim ||
            gc.status == f2fs::Status::NoSpace);
    } else {
      CHECK(engine.recover() == f2fs::Status::Ok);
    }

    if (step % 400U == 0U) {
      CHECK(engine.verify_consistency().ok);
    }
  }
  CHECK(engine.checkpoint() == f2fs::Status::Ok);
  CHECK(engine.verify_consistency().ok);
}

void test_invalid_arguments() {
  f2fs::Engine engine(make_config(4U, 2U));
  CHECK(engine.write_block(999999U, 0U, f2fs::StreamId::HotData, 0U).status ==
        f2fs::Status::InvalidArgument);
  CHECK(engine.write_block(1U, 0U, static_cast<f2fs::StreamId>(99U), 0U).status ==
        f2fs::Status::InvalidArgument);
  CHECK(engine.free_nid(999999U) == f2fs::Status::InvalidArgument);
  CHECK(engine.select_gc_victim(f2fs::GcPolicy::Greedy, nullptr) ==
        f2fs::Status::InvalidArgument);
  CHECK(!engine.segment_info(100U).has_value());
  CHECK(!engine.ssa_entry(999999U).has_value());
}

struct TestCase {
  const char* name;
  void (*function)();
};

}  // namespace

int main() {
  const std::array<TestCase, 17U> tests{{
      {"lfs_and_tables", test_lfs_and_tables},
      {"checkpoint_protected_bitmap", test_checkpoint_protected_bitmap},
      {"ssr_hole_reuse", test_ssr_hole_reuse},
      {"ssr_skips_protected_hole", test_ssr_skips_protected_hole},
      {"empty_segment_protection", test_empty_segment_protected_until_checkpoint},
      {"ssr_temperature_preference", test_ssr_temperature_preference},
      {"gc_victim_selection", test_gc_victim_selection},
      {"gc_migration_and_protection", test_gc_migration_and_protection},
      {"gc_excludes_active_streams", test_gc_excludes_active_streams},
      {"checkpoint_rollback", test_checkpoint_rollback},
      {"recover_before_first_checkpoint", test_recover_before_first_checkpoint},
      {"recover_rolls_back_gc", test_recover_rolls_back_gc},
      {"six_streams", test_six_streams},
      {"foreground_gc", test_foreground_gc},
      {"mixed_workload", test_mixed_workload},
      {"randomized_workload", test_randomized_workload},
      {"invalid_arguments", test_invalid_arguments},
  }};

  for (const TestCase& test : tests) {
    const int failures_before = g_failures;
    test.function();
    if (g_failures == failures_before) {
      std::printf("PASS %s\n", test.name);
    } else {
      std::printf("FAIL %s\n", test.name);
    }
  }

  std::printf("%d checks, %d failures\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
