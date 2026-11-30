#include "nand_ftl/ftl.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <utility>
#include <vector>

namespace {

int g_failures = 0;

#define CHECK_TRUE(condition)                                                \
  do {                                                                       \
    if (!(condition)) {                                                      \
      std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, \
                   #condition);                                              \
      ++g_failures;                                                          \
      return false;                                                          \
    }                                                                        \
  } while (false)

#define CHECK_STATUS(expression, expected)                                   \
  do {                                                                       \
    const nand_ftl::Status actual_status = (expression);                     \
    if (actual_status != (expected)) {                                       \
      std::fprintf(stderr, "%s:%d: status %u != %u\n", __FILE__, __LINE__,   \
                   static_cast<unsigned>(actual_status),                     \
                   static_cast<unsigned>(expected));                         \
      ++g_failures;                                                          \
      return false;                                                          \
    }                                                                        \
  } while (false)

uint64_t mix64(uint64_t value) {
  value = (value ^ (value >> 30U)) * 0xBF58476D1CE4E5B9ULL;
  value = (value ^ (value >> 27U)) * 0x94D049BB133111EBULL;
  return value ^ (value >> 31U);
}

class Rng {
 public:
  explicit Rng(uint64_t seed) : state_(seed == 0U ? 1U : seed) {}

  uint64_t next_u64() {
    state_ += 0x9E3779B97F4A7C15ULL;
    return mix64(state_);
  }

  uint32_t below(uint32_t bound) {
    if (bound == 0U) {
      return 0U;
    }
    return static_cast<uint32_t>(
        next_u64() % static_cast<uint64_t>(bound));
  }

 private:
  uint64_t state_;
};

void make_page(uint32_t lba, uint32_t version, std::vector<uint8_t>& out) {
  uint64_t state = (static_cast<uint64_t>(lba) << 32U) ^
                   (static_cast<uint64_t>(version) * 0xD6E8FEB86659FD93ULL);
  for (size_t i = 0; i < out.size(); ++i) {
    state = mix64(state + static_cast<uint64_t>(i));
    out[i] = static_cast<uint8_t>((state >> 56U) & 0xFFU);
  }
}

struct Model {
  explicit Model(uint32_t logical_pages, uint32_t page_bytes)
      : present(logical_pages, false),
        version(logical_pages, 0U),
        page_size(page_bytes) {}

  std::vector<bool> present;
  std::vector<uint32_t> version;
  uint32_t page_size;
};

bool check_invariants(const nand_ftl::Ftl& ftl, const char* where) {
  if (!ftl.validate()) {
    const nand_ftl::ValidationIssue& issue = ftl.validation_issue();
    std::fprintf(stderr,
                 "%s: invariant failure: %s peb=%u page=%u lba=%u\n", where,
                 issue.reason, issue.peb, issue.page, issue.lba);
    ++g_failures;
    return false;
  }
  return true;
}

bool verify_model(const nand_ftl::Ftl& ftl, const Model& model,
                  const char* where) {
  std::vector<uint8_t> expected(model.page_size);
  std::vector<uint8_t> actual(model.page_size);

  for (uint32_t lba = 0; lba < model.present.size(); ++lba) {
    const nand_ftl::Status status =
        ftl.read(lba, actual.data(), actual.size());
    if (!model.present[lba]) {
      if (status != nand_ftl::Status::NotFound) {
        std::fprintf(stderr, "%s: lba %u unexpectedly present (status %u)\n",
                     where, lba, static_cast<unsigned>(status));
        ++g_failures;
        return false;
      }
      continue;
    }
    if (status != nand_ftl::Status::Ok) {
      std::fprintf(stderr, "%s: lba %u read failed (status %u)\n", where, lba,
                   static_cast<unsigned>(status));
      ++g_failures;
      return false;
    }
    make_page(lba, model.version[lba], expected);
    if (std::memcmp(expected.data(), actual.data(), expected.size()) != 0) {
      std::fprintf(stderr, "%s: lba %u payload mismatch\n", where, lba);
      ++g_failures;
      return false;
    }
  }
  return true;
}

bool write_tracked(nand_ftl::Ftl& ftl, Model& model, uint32_t lba) {
  const uint32_t version = model.version[lba] + 1U;
  std::vector<uint8_t> payload(model.page_size);
  make_page(lba, version, payload);
  const nand_ftl::Status status =
      ftl.write(lba, payload.data(), payload.size());
  if (status != nand_ftl::Status::Ok) {
    return false;
  }
  model.version[lba] = version;
  model.present[lba] = true;
  return true;
}

bool test_basic_mapping_and_trim() {
  nand_ftl::Config config;
  config.total_blocks = 16U;
  config.pages_per_block = 8U;
  config.page_size = 64U;
  config.op_reserve_blocks = 4U;
  config.logical_pages = 80U;
  config.max_pe_cycles = 1000U;
  config.wear_delta_threshold = 4U;

  nand_ftl::Ftl ftl(config);
  Model model(config.logical_pages, config.page_size);

  for (uint32_t lba = 0; lba < config.logical_pages; ++lba) {
    CHECK_TRUE(write_tracked(ftl, model, lba));
  }
  CHECK_TRUE(check_invariants(ftl, "basic fill"));
  CHECK_TRUE(verify_model(ftl, model, "basic fill"));

  for (uint32_t pass = 0; pass < 3U; ++pass) {
    for (uint32_t lba = 0; lba < config.logical_pages; lba += 2U) {
      CHECK_TRUE(write_tracked(ftl, model, lba));
    }
    CHECK_TRUE(check_invariants(ftl, "basic overwrite"));
    CHECK_TRUE(verify_model(ftl, model, "basic overwrite"));
  }

  const nand_ftl::Mapping mapping_before = ftl.mapping(5U);
  CHECK_TRUE(mapping_before.peb != nand_ftl::kInvalidIndex);
  CHECK_STATUS(ftl.trim(5U), nand_ftl::Status::Ok);
  model.present[5U] = false;
  std::vector<uint8_t> read_buffer(config.page_size);
  CHECK_STATUS(ftl.read(5U, read_buffer.data(), read_buffer.size()),
               nand_ftl::Status::NotFound);
  CHECK_TRUE(check_invariants(ftl, "basic trim"));
  CHECK_TRUE(verify_model(ftl, model, "basic trim"));

  const nand_ftl::Stats& stats = ftl.stats();
  CHECK_TRUE(stats.host_pages_written > 0U);
  CHECK_TRUE(stats.physical_pages_written ==
             stats.host_pages_written + stats.internal_pages_written);
  CHECK_TRUE(stats.physical_pages_written >= stats.host_pages_written);
  CHECK_TRUE(stats.trims == 1U);
  CHECK_TRUE(!ftl.is_read_only());
  CHECK_TRUE(ftl.bad_block_table().empty());
  CHECK_TRUE(ftl.op_spare_count() == config.op_reserve_blocks);
  return true;
}

struct SkewResult {
  uint32_t final_spread = 0;
  uint32_t worst_spread_after_warmup = 0;
  uint32_t best_spread_after_warmup = 0;
  uint32_t max_erase = 0;
  uint32_t min_erase = 0;
  double stddev = 0.0;
  nand_ftl::Stats stats;
  uint64_t host_writes = 0;
  bool all_writes_ok = true;
  bool invariants_ok = true;
};

SkewResult run_hot_cold_workload(bool enable_static_wl, uint64_t seed,
                                 uint32_t extra_writes) {
  nand_ftl::Config config;
  config.total_blocks = 128U;
  config.pages_per_block = 32U;
  config.page_size = 64U;
  config.op_reserve_blocks = 16U;
  config.logical_pages = 2048U;
  config.max_pe_cycles = 20000U;
  config.wear_delta_threshold = 8U;
  config.wl_min_improvement = 2U;
  config.wl_cooldown_ops = 16U;
  config.wl_min_age_ops = 256U;
  config.gc_low_watermark_blocks = 8U;
  config.readonly_safety_blocks = 3U;
  config.enable_static_wl = enable_static_wl;

  nand_ftl::Ftl ftl(config);
  Rng rng(seed);
  std::vector<uint8_t> payload(config.page_size);
  uint32_t version = 0U;

  SkewResult result;
  const uint32_t hot_lbas = config.logical_pages / 10U;
  const uint32_t warm_span = config.logical_pages / 10U;

  for (uint32_t lba = 0; lba < config.logical_pages; ++lba) {
    ++version;
    make_page(lba, version, payload);
    if (ftl.write(lba, payload.data(), payload.size()) !=
        nand_ftl::Status::Ok) {
      result.all_writes_ok = false;
      return result;
    }
    ++result.host_writes;
  }

  const uint32_t warmup_checkpoint = extra_writes / 2U;
  for (uint32_t i = 0; i < extra_writes; ++i) {
    uint32_t lba = 0U;
    if (rng.below(100U) < 90U) {
      lba = rng.below(hot_lbas);
    } else {
      lba = hot_lbas + rng.below(warm_span);
    }
    ++version;
    if (version == 0U) {
      version = 1U;
    }
    make_page(lba, version, payload);
    if (ftl.write(lba, payload.data(), payload.size()) !=
        nand_ftl::Status::Ok) {
      result.all_writes_ok = false;
      break;
    }
    ++result.host_writes;

    if (i >= warmup_checkpoint && (i % 1000U) == 0U) {
      const nand_ftl::WearStats wear = ftl.wear_stats();
      if (result.worst_spread_after_warmup == 0U ||
          wear.spread() > result.worst_spread_after_warmup) {
        result.worst_spread_after_warmup = wear.spread();
      }
      if (result.best_spread_after_warmup == 0U ||
          wear.spread() < result.best_spread_after_warmup) {
        result.best_spread_after_warmup = wear.spread();
      }
    }
    if ((i % 10000U) == 0U && !check_invariants(ftl, "skew workload")) {
      result.invariants_ok = false;
      break;
    }
  }

  const nand_ftl::WearStats wear = ftl.wear_stats();
  result.final_spread = wear.spread();
  result.max_erase = wear.max_erase_count;
  result.min_erase = wear.min_erase_count;
  result.stddev = wear.stddev;
  result.stats = ftl.stats();
  if (!check_invariants(ftl, "skew final")) {
    result.invariants_ok = false;
  }
  return result;
}

bool test_static_wear_leveling_bounds_skew() {
  constexpr uint32_t kExtraWrites = 240000U;
  const SkewResult without_wl =
      run_hot_cold_workload(false, 0x123456789ABCDEF0ULL, kExtraWrites);
  const SkewResult with_wl =
      run_hot_cold_workload(true, 0x123456789ABCDEF0ULL, kExtraWrites);

  std::printf(
      "skew: static_wl=off spread=%u max=%u min=%u stddev=%.2f waf=%.3f\n",
      without_wl.final_spread, without_wl.max_erase, without_wl.min_erase,
      without_wl.stddev, without_wl.stats.write_amplification());
  std::printf(
      "skew: static_wl=on  spread=%u max=%u min=%u stddev=%.2f waf=%.3f "
      "wl_runs=%llu wl_pages=%llu gc_runs=%llu gc_pages=%llu\n",
      with_wl.final_spread, with_wl.max_erase, with_wl.min_erase,
      with_wl.stddev, with_wl.stats.write_amplification(),
      static_cast<unsigned long long>(with_wl.stats.static_wl_runs),
      static_cast<unsigned long long>(with_wl.stats.static_wl_pages_moved),
      static_cast<unsigned long long>(with_wl.stats.gc_runs),
      static_cast<unsigned long long>(with_wl.stats.gc_pages_copied));

  CHECK_TRUE(without_wl.all_writes_ok);
  CHECK_TRUE(with_wl.all_writes_ok);
  CHECK_TRUE(without_wl.invariants_ok);
  CHECK_TRUE(with_wl.invariants_ok);
  CHECK_TRUE(without_wl.host_writes == with_wl.host_writes);

  CHECK_TRUE(without_wl.final_spread > 24U);
  CHECK_TRUE(with_wl.worst_spread_after_warmup <= 12U);
  CHECK_TRUE(with_wl.final_spread <= 10U);
  CHECK_TRUE(with_wl.stddev < without_wl.stddev);
  CHECK_TRUE(with_wl.stats.static_wl_runs > 0U);
  CHECK_TRUE(with_wl.stats.static_wl_pages_moved > 0U);
  CHECK_TRUE(with_wl.stats.static_wl_runs < with_wl.host_writes / 100U);
  CHECK_TRUE(with_wl.stats.static_wl_pages_moved < with_wl.host_writes / 8U);

  CHECK_TRUE(with_wl.stats.physical_pages_written ==
             with_wl.stats.host_pages_written +
                 with_wl.stats.internal_pages_written);
  CHECK_TRUE(with_wl.stats.write_amplification() > 1.0);
  CHECK_TRUE(without_wl.stats.write_amplification() > 1.0);
  CHECK_TRUE(with_wl.stats.write_amplification() <
             without_wl.stats.write_amplification() * 1.5);
  CHECK_TRUE(with_wl.stats.host_pages_written == with_wl.host_writes);
  const double expected_waf =
      static_cast<double>(with_wl.stats.physical_pages_written) /
      static_cast<double>(with_wl.stats.host_pages_written);
  CHECK_TRUE(std::fabs(with_wl.stats.write_amplification() - expected_waf) <
             1.0e-12);
  return true;
}

bool test_dynamic_min_wear_allocation() {
  nand_ftl::Config config;
  config.total_blocks = 128U;
  config.pages_per_block = 32U;
  config.page_size = 64U;
  config.op_reserve_blocks = 16U;
  config.logical_pages = 2048U;
  config.max_pe_cycles = 20000U;
  config.wear_delta_threshold = 8U;
  config.wl_min_improvement = 2U;
  config.wl_cooldown_ops = 16U;
  config.wl_min_age_ops = 256U;
  config.gc_low_watermark_blocks = 8U;
  config.readonly_safety_blocks = 3U;

  nand_ftl::Ftl ftl(config);
  Rng rng(0xC0FFEEULL);
  std::vector<uint8_t> payload(config.page_size);
  uint32_t version = 0U;
  for (uint32_t lba = 0; lba < config.logical_pages; ++lba) {
    ++version;
    make_page(lba, version, payload);
    CHECK_STATUS(ftl.write(lba, payload.data(), payload.size()),
                 nand_ftl::Status::Ok);
  }

  const uint32_t hot_lbas = config.logical_pages / 10U;
  const uint32_t warm_span = config.logical_pages / 10U;
  for (uint32_t i = 0; i < 100000U; ++i) {
    const uint32_t lba =
        rng.below(100U) < 90U ? rng.below(hot_lbas)
                              : hot_lbas + rng.below(warm_span);
    ++version;
    make_page(lba, version, payload);
    CHECK_STATUS(ftl.write(lba, payload.data(), payload.size()),
                 nand_ftl::Status::Ok);
  }
  CHECK_TRUE(check_invariants(ftl, "dynamic-min precheck"));

  ftl.set_static_wl_enabled(false);
  ftl.set_gc_enabled(false);

  for (uint32_t attempt = 0; attempt < 256U; ++attempt) {
    std::vector<std::pair<uint32_t, uint32_t>> before;
    uint32_t minimum_erase = nand_ftl::kInvalidIndex;
    for (uint32_t peb = 0; peb < config.total_blocks; ++peb) {
      const nand_ftl::Block& block = ftl.block(peb);
      if (block.state == nand_ftl::PebState::Free && !block.op_reserved) {
        before.emplace_back(block.erase_count, peb);
        minimum_erase = std::min(minimum_erase, block.erase_count);
      }
    }
    CHECK_TRUE(!before.empty());
    CHECK_TRUE(minimum_erase != nand_ftl::kInvalidIndex);

    const uint32_t lba = rng.below(config.logical_pages);
    ++version;
    make_page(lba, version, payload);
    CHECK_STATUS(ftl.write(lba, payload.data(), payload.size()),
                 nand_ftl::Status::Ok);

    std::vector<std::pair<uint32_t, uint32_t>> after;
    for (uint32_t peb = 0; peb < config.total_blocks; ++peb) {
      const nand_ftl::Block& block = ftl.block(peb);
      if (block.state == nand_ftl::PebState::Free && !block.op_reserved) {
        after.emplace_back(block.erase_count, peb);
      }
    }
    if (after.size() + 1U != before.size()) {
      continue;
    }

    bool found_removed = false;
    for (const auto& entry : before) {
      const bool still_free =
          std::find(after.begin(), after.end(), entry) != after.end();
      if (!still_free) {
        found_removed = true;
        CHECK_TRUE(entry.first == minimum_erase);
        CHECK_TRUE(!ftl.is_read_only());
        CHECK_TRUE(check_invariants(ftl, "dynamic-min allocation"));
        return true;
      }
    }
    CHECK_TRUE(found_removed);
  }
  CHECK_TRUE(false);
  return false;
}

struct InjectionState {
  nand_ftl::Ftl* ftl = nullptr;
  uint32_t host_budget = 0U;
  uint32_t erase_budget = 0U;
  uint32_t host_hits = 0U;
  uint32_t erase_hits = 0U;
};

bool test_bad_block_rescue_zero_loss() {
  nand_ftl::Config config;
  config.total_blocks = 64U;
  config.pages_per_block = 16U;
  config.page_size = 64U;
  config.op_reserve_blocks = 8U;
  config.logical_pages = 640U;
  config.max_pe_cycles = 5000U;
  config.wear_delta_threshold = 4U;
  config.wl_cooldown_ops = 8U;
  config.gc_low_watermark_blocks = 4U;
  config.readonly_safety_blocks = 2U;
  config.max_write_retries = 16U;

  nand_ftl::Ftl ftl(config);
  Model model(config.logical_pages, config.page_size);
  for (uint32_t lba = 0; lba < config.logical_pages; ++lba) {
    CHECK_TRUE(write_tracked(ftl, model, lba));
  }
  CHECK_TRUE(check_invariants(ftl, "bad-block warmup"));

  InjectionState injection;
  injection.ftl = &ftl;
  injection.host_budget = 5U;
  injection.erase_budget = 3U;
  ftl.set_fault_injector([&injection](const nand_ftl::FaultEvent& event) {
    if (event.op == nand_ftl::FaultOp::Program &&
        event.source == nand_ftl::WriteSource::Host &&
        injection.host_budget > 0U) {
      const nand_ftl::Block& block = injection.ftl->block(event.peb);
      if (block.valid_pages >= 4U) {
        --injection.host_budget;
        ++injection.host_hits;
        return true;
      }
    }
    if (event.op == nand_ftl::FaultOp::Erase &&
        injection.erase_budget > 0U) {
      --injection.erase_budget;
      ++injection.erase_hits;
      return true;
    }
    return false;
  });

  Rng rng(0x0BAD5EEDULL);
  const uint32_t hot_lbas = config.logical_pages / 8U;
  for (uint32_t i = 0; i < 4000U; ++i) {
    uint32_t lba = 0U;
    if (rng.below(100U) < 85U) {
      lba = rng.below(hot_lbas);
    } else {
      lba = rng.below(config.logical_pages);
    }
    CHECK_TRUE(write_tracked(ftl, model, lba));
    if ((i % 100U) == 0U) {
      CHECK_TRUE(check_invariants(ftl, "bad-block workload"));
      CHECK_TRUE(verify_model(ftl, model, "bad-block workload"));
    }
  }

  ftl.set_fault_injector(nullptr);
  CHECK_TRUE(check_invariants(ftl, "bad-block final"));
  CHECK_TRUE(verify_model(ftl, model, "bad-block final"));

  CHECK_TRUE(!ftl.is_read_only());
  CHECK_TRUE(injection.host_hits == 5U);
  CHECK_TRUE(injection.erase_hits == 3U);
  CHECK_TRUE(ftl.bad_block_table().size() ==
             static_cast<size_t>(injection.host_hits + injection.erase_hits));
  CHECK_TRUE(ftl.stats().rescued_pages > 0U);
  CHECK_TRUE(ftl.stats().rescue_failures == 0U);
  CHECK_TRUE(ftl.stats().bad_blocks == ftl.bad_block_table().size());
  CHECK_TRUE(ftl.op_spare_count() ==
             config.op_reserve_blocks - injection.host_hits);
  return true;
}

bool test_op_exhaustion_read_only() {
  nand_ftl::Config config;
  config.total_blocks = 32U;
  config.pages_per_block = 8U;
  config.page_size = 64U;
  config.op_reserve_blocks = 2U;
  config.logical_pages = 160U;
  config.max_pe_cycles = 5000U;
  config.wear_delta_threshold = 4U;
  config.gc_low_watermark_blocks = 2U;
  config.readonly_safety_blocks = 1U;
  config.max_write_retries = 16U;

  nand_ftl::Ftl ftl(config);
  Model model(config.logical_pages, config.page_size);
  for (uint32_t lba = 0; lba < config.logical_pages; ++lba) {
    CHECK_TRUE(write_tracked(ftl, model, lba));
  }
  CHECK_TRUE(check_invariants(ftl, "op-exhaust warmup"));

  InjectionState injection;
  injection.ftl = &ftl;
  injection.host_budget = 100U;
  ftl.set_fault_injector([&injection](const nand_ftl::FaultEvent& event) {
    if (event.op == nand_ftl::FaultOp::Program &&
        event.source == nand_ftl::WriteSource::Host &&
        injection.host_budget > 0U) {
      const nand_ftl::Block& block = injection.ftl->block(event.peb);
      if (block.valid_pages >= 1U) {
        --injection.host_budget;
        ++injection.host_hits;
        return true;
      }
    }
    return false;
  });

  Rng rng(0xDEADBEEFULL);
  for (uint32_t i = 0; i < 40U && !ftl.is_read_only(); ++i) {
    const uint32_t lba = rng.below(config.logical_pages);
    std::vector<uint8_t> payload(config.page_size);
    make_page(lba, model.version[lba] + 1U, payload);
    const nand_ftl::Status status =
        ftl.write(lba, payload.data(), payload.size());
    if (status == nand_ftl::Status::Ok) {
      model.version[lba] += 1U;
      model.present[lba] = true;
    }
  }
  ftl.set_fault_injector(nullptr);

  CHECK_TRUE(ftl.is_read_only());
  CHECK_TRUE(ftl.op_spare_count() == 0U);
  CHECK_TRUE(ftl.stats().read_only_events == 1U);
  CHECK_TRUE(ftl.bad_block_table().size() >= 3U);
  CHECK_TRUE(check_invariants(ftl, "op-exhaust read-only"));
  CHECK_TRUE(verify_model(ftl, model, "op-exhaust read-only"));
  CHECK_STATUS(ftl.write(0U, model.version.data(), config.page_size),
               nand_ftl::Status::ReadOnly);
  CHECK_STATUS(ftl.trim(0U), nand_ftl::Status::ReadOnly);

  bool bad_block_with_valid_data = false;
  for (const nand_ftl::BbtEntry& entry : ftl.bad_block_table()) {
    if (ftl.block(entry.peb).valid_pages > 0U) {
      bad_block_with_valid_data = true;
    }
  }
  CHECK_TRUE(bad_block_with_valid_data);
  return true;
}

bool test_rescue_target_failure_read_only() {
  nand_ftl::Config config;
  config.total_blocks = 32U;
  config.pages_per_block = 8U;
  config.page_size = 64U;
  config.op_reserve_blocks = 2U;
  config.logical_pages = 96U;
  config.max_pe_cycles = 5000U;
  config.wear_delta_threshold = 4U;
  config.gc_low_watermark_blocks = 2U;
  config.readonly_safety_blocks = 1U;
  config.max_write_retries = 16U;

  nand_ftl::Ftl ftl(config);
  Model model(config.logical_pages, config.page_size);
  for (uint32_t lba = 0; lba < config.logical_pages; ++lba) {
    CHECK_TRUE(write_tracked(ftl, model, lba));
  }
  CHECK_TRUE(check_invariants(ftl, "rescue-target warmup"));

  InjectionState injection;
  injection.ftl = &ftl;
  injection.host_budget = 1U;
  uint32_t rescue_budget = 100U;
  uint32_t rescue_hits = 0U;
  ftl.set_fault_injector([&](const nand_ftl::FaultEvent& event) {
    if (event.op == nand_ftl::FaultOp::Program &&
        event.source == nand_ftl::WriteSource::Host &&
        injection.host_budget > 0U) {
      const nand_ftl::Block& block = injection.ftl->block(event.peb);
      if (block.valid_pages >= 2U) {
        --injection.host_budget;
        ++injection.host_hits;
        return true;
      }
    }
    if (event.op == nand_ftl::FaultOp::Program &&
        event.source == nand_ftl::WriteSource::Rescue &&
        rescue_budget > 0U) {
      --rescue_budget;
      ++rescue_hits;
      return true;
    }
    return false;
  });

  uint32_t version = 0U;
  std::vector<uint8_t> payload(config.page_size);
  for (uint32_t i = 0; i < 64U && !ftl.is_read_only(); ++i) {
    const uint32_t lba = i % config.logical_pages;
    ++version;
    make_page(lba, version, payload);
    const nand_ftl::Status status =
        ftl.write(lba, payload.data(), payload.size());
    if (status == nand_ftl::Status::Ok) {
      model.version[lba] = version;
      model.present[lba] = true;
    } else {
      CHECK_TRUE(status == nand_ftl::Status::ReadOnly);
    }
  }
  ftl.set_fault_injector(nullptr);

  CHECK_TRUE(ftl.is_read_only());
  CHECK_TRUE(injection.host_hits == 1U);
  CHECK_TRUE(rescue_hits == config.op_reserve_blocks);
  CHECK_TRUE(ftl.op_spare_count() == 0U);
  CHECK_TRUE(ftl.stats().rescue_failures == 1U);
  CHECK_TRUE(ftl.stats().read_only_events == 1U);
  CHECK_TRUE(ftl.bad_block_table().size() ==
             static_cast<size_t>(1U + config.op_reserve_blocks));
  CHECK_TRUE(check_invariants(ftl, "rescue-target read-only"));
  CHECK_TRUE(verify_model(ftl, model, "rescue-target read-only"));
  CHECK_STATUS(ftl.write(0U, payload.data(), payload.size()),
               nand_ftl::Status::ReadOnly);

  bool bad_block_with_valid_data = false;
  for (const nand_ftl::BbtEntry& entry : ftl.bad_block_table()) {
    if (ftl.block(entry.peb).valid_pages > 0U) {
      bad_block_with_valid_data = true;
    }
  }
  CHECK_TRUE(bad_block_with_valid_data);
  return true;
}

bool test_wear_out_retirement() {
  nand_ftl::Config config;
  config.total_blocks = 12U;
  config.pages_per_block = 4U;
  config.page_size = 32U;
  config.op_reserve_blocks = 2U;
  config.logical_pages = 24U;
  config.max_pe_cycles = 2U;
  config.wear_delta_threshold = 100U;
  config.gc_low_watermark_blocks = 2U;
  config.readonly_safety_blocks = 1U;

  nand_ftl::Ftl ftl(config);
  Model model(config.logical_pages, config.page_size);
  for (uint32_t lba = 0; lba < config.logical_pages; ++lba) {
    CHECK_TRUE(write_tracked(ftl, model, lba));
  }
  CHECK_TRUE(check_invariants(ftl, "wear-out warmup"));

  Rng rng(0x5A5A1234ULL);
  for (uint32_t i = 0; i < 2000U; ++i) {
    const uint32_t lba = rng.below(config.logical_pages);
    (void)write_tracked(ftl, model, lba);
  }

  CHECK_TRUE(check_invariants(ftl, "wear-out final"));
  CHECK_TRUE(verify_model(ftl, model, "wear-out final"));
  CHECK_TRUE(!ftl.bad_block_table().empty());

  bool saw_wear_out = false;
  for (const nand_ftl::BbtEntry& entry : ftl.bad_block_table()) {
    if (entry.reason == nand_ftl::BadReason::WearOut) {
      saw_wear_out = true;
    }
    CHECK_TRUE(entry.erase_count <= config.max_pe_cycles);
  }
  CHECK_TRUE(saw_wear_out);
  for (uint32_t peb = 0; peb < config.total_blocks; ++peb) {
    CHECK_TRUE(ftl.block(peb).erase_count <= config.max_pe_cycles);
  }
  return true;
}

bool test_randomized_invariants_with_faults() {
  nand_ftl::Config config;
  config.total_blocks = 48U;
  config.pages_per_block = 8U;
  config.page_size = 32U;
  config.op_reserve_blocks = 6U;
  config.logical_pages = 280U;
  config.max_pe_cycles = 8000U;
  config.wear_delta_threshold = 4U;
  config.wl_cooldown_ops = 8U;
  config.gc_low_watermark_blocks = 4U;
  config.readonly_safety_blocks = 2U;
  config.max_write_retries = 12U;

  nand_ftl::Ftl ftl(config);
  Model model(config.logical_pages, config.page_size);
  for (uint32_t lba = 0; lba < config.logical_pages; ++lba) {
    CHECK_TRUE(write_tracked(ftl, model, lba));
  }

  InjectionState injection;
  injection.ftl = &ftl;
  injection.host_budget = 4U;
  injection.erase_budget = 2U;
  ftl.set_fault_injector([&injection](const nand_ftl::FaultEvent& event) {
    if (event.op == nand_ftl::FaultOp::Program &&
        event.source == nand_ftl::WriteSource::Host &&
        injection.host_budget > 0U) {
      const nand_ftl::Block& block = injection.ftl->block(event.peb);
      if (block.valid_pages >= 2U) {
        --injection.host_budget;
        ++injection.host_hits;
        return true;
      }
    }
    if (event.op == nand_ftl::FaultOp::Erase &&
        injection.erase_budget > 0U) {
      --injection.erase_budget;
      ++injection.erase_hits;
      return true;
    }
    return false;
  });

  Rng rng(0xFEEDFACE12345678ULL);
  for (uint32_t i = 0; i < 12000U; ++i) {
    const uint32_t lba = rng.below(config.logical_pages);
    if (rng.below(10U) == 0U) {
      const nand_ftl::Status status = ftl.trim(lba);
      if (status == nand_ftl::Status::Ok) {
        model.present[lba] = false;
      } else {
        CHECK_TRUE(status == nand_ftl::Status::NotFound);
      }
    } else {
      std::vector<uint8_t> payload(config.page_size);
      const uint32_t version = model.version[lba] + 1U;
      make_page(lba, version, payload);
      const nand_ftl::Status status =
          ftl.write(lba, payload.data(), payload.size());
      if (status == nand_ftl::Status::Ok) {
        model.version[lba] = version;
        model.present[lba] = true;
      } else {
        CHECK_TRUE(status == nand_ftl::Status::ReadOnly);
        break;
      }
    }
    CHECK_TRUE(check_invariants(ftl, "randomized invariants"));
  }

  ftl.set_fault_injector(nullptr);
  CHECK_TRUE(check_invariants(ftl, "randomized final"));
  CHECK_TRUE(verify_model(ftl, model, "randomized final"));
  CHECK_TRUE(injection.host_hits == 4U);
  CHECK_TRUE(injection.erase_hits == 2U);
  CHECK_TRUE(!ftl.is_read_only());
  CHECK_TRUE(ftl.stats().physical_pages_written ==
             ftl.stats().host_pages_written +
                 ftl.stats().internal_pages_written);
  return true;
}

bool test_geometry_and_api_errors() {
  nand_ftl::Config bad;
  bad.total_blocks = 4U;
  bad.pages_per_block = 4U;
  bad.op_reserve_blocks = 4U;
  bool threw = false;
  try {
    nand_ftl::Ftl ftl(bad);
    (void)ftl;
  } catch (const std::invalid_argument&) {
    threw = true;
  }
  CHECK_TRUE(threw);

  nand_ftl::Config config;
  config.total_blocks = 12U;
  config.pages_per_block = 4U;
  config.page_size = 16U;
  config.op_reserve_blocks = 2U;
  config.logical_pages = 32U;
  nand_ftl::Ftl ftl(config);
  std::vector<uint8_t> buffer(config.page_size);
  CHECK_STATUS(ftl.write(config.logical_pages, buffer.data(), buffer.size()),
               nand_ftl::Status::InvalidArgument);
  CHECK_STATUS(ftl.write(0U, nullptr, buffer.size()),
               nand_ftl::Status::InvalidArgument);
  CHECK_STATUS(ftl.write(0U, buffer.data(), buffer.size() - 1U),
               nand_ftl::Status::InvalidArgument);
  CHECK_STATUS(ftl.read(0U, buffer.data(), buffer.size()),
               nand_ftl::Status::NotFound);
  CHECK_STATUS(ftl.trim(0U), nand_ftl::Status::NotFound);
  CHECK_TRUE(check_invariants(ftl, "api errors"));
  return true;
}

}  // namespace

int main() {
  struct TestCase {
    const char* name;
    bool (*run)();
  };

  const TestCase tests[] = {
      {"basic_mapping_and_trim", test_basic_mapping_and_trim},
      {"dynamic_min_wear_allocation", test_dynamic_min_wear_allocation},
      {"static_wear_leveling_bounds_skew",
       test_static_wear_leveling_bounds_skew},
      {"bad_block_rescue_zero_loss", test_bad_block_rescue_zero_loss},
      {"op_exhaustion_read_only", test_op_exhaustion_read_only},
      {"rescue_target_failure_read_only",
       test_rescue_target_failure_read_only},
      {"wear_out_retirement", test_wear_out_retirement},
      {"randomized_invariants_with_faults",
       test_randomized_invariants_with_faults},
      {"geometry_and_api_errors", test_geometry_and_api_errors},
  };

  for (const TestCase& test : tests) {
    const int before = g_failures;
    const bool ok = test.run();
    if (ok && g_failures == before) {
      std::printf("[PASS] %s\n", test.name);
    } else {
      std::printf("[FAIL] %s\n", test.name);
    }
  }

  if (g_failures != 0) {
    std::fprintf(stderr, "%d check(s) failed\n", g_failures);
    return 1;
  }
  std::printf("all tests passed\n");
  return 0;
}
