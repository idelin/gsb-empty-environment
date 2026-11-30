#ifndef NAND_FTL_FTL_HPP
#define NAND_FTL_FTL_HPP

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <iterator>
#include <limits>
#include <set>
#include <stdexcept>
#include <utility>
#include <vector>

namespace nand_ftl {

constexpr uint32_t kInvalidIndex = std::numeric_limits<uint32_t>::max();

enum class PebState : uint8_t {
  Free = 0,
  Active,
  Full,
  Bad,
};

enum class PageState : uint8_t {
  Erased = 0,
  Staged,
  Valid,
  Invalid,
};

enum class Status : uint8_t {
  Ok = 0,
  NotFound,
  ReadOnly,
  NoSpace,
  InvalidArgument,
  MediaError,
};

enum class FaultOp : uint8_t {
  Program = 0,
  Erase,
};

enum class WriteSource : uint8_t {
  Host = 0,
  Gc,
  StaticWl,
  Rescue,
};

enum class BadReason : uint8_t {
  ProgramFault = 0,
  EraseFault,
  WearOut,
};

struct FaultEvent {
  FaultOp op;
  WriteSource source;
  uint32_t peb;
  uint32_t page;
};

using FaultInjector = std::function<bool(const FaultEvent&)>;

struct Config {
  uint32_t total_blocks = 256;
  uint32_t pages_per_block = 64;
  uint32_t page_size = 512;
  uint32_t logical_pages = 0;
  uint32_t op_reserve_blocks = 16;
  uint32_t max_pe_cycles = 3000;

  uint32_t wear_delta_threshold = 12;
  uint32_t wl_min_improvement = 2;
  uint32_t wl_cooldown_ops = 32;
  uint32_t wl_min_age_ops = 256;

  uint32_t gc_low_watermark_blocks = 8;
  uint32_t readonly_safety_blocks = 3;
  uint32_t max_write_retries = 8;

  double gc_wear_penalty = 0.5;
  bool enable_gc = true;
  bool enable_static_wl = true;
};

struct Block {
  PebState state = PebState::Free;
  uint32_t erase_count = 0;
  uint32_t write_cursor = 0;
  uint32_t valid_pages = 0;
  uint32_t invalid_pages = 0;
  bool op_reserved = false;
  uint64_t last_write_seq = 0;
};

struct Mapping {
  uint32_t peb = kInvalidIndex;
  uint32_t page = kInvalidIndex;
};

struct BbtEntry {
  uint32_t peb = kInvalidIndex;
  uint32_t erase_count = 0;
  BadReason reason = BadReason::ProgramFault;
  uint64_t sequence = 0;
};

struct Stats {
  uint64_t host_pages_written = 0;
  uint64_t host_write_attempts = 0;
  uint64_t host_write_faults = 0;
  uint64_t physical_pages_written = 0;
  uint64_t internal_pages_written = 0;
  uint64_t program_faults = 0;
  uint64_t erase_operations = 0;
  uint64_t erase_faults = 0;
  uint64_t gc_runs = 0;
  uint64_t gc_pages_copied = 0;
  uint64_t static_wl_runs = 0;
  uint64_t static_wl_pages_moved = 0;
  uint64_t bad_blocks = 0;
  uint64_t rescued_pages = 0;
  uint64_t rescue_failures = 0;
  uint64_t op_spares_used = 0;
  uint64_t read_only_events = 0;
  uint64_t trims = 0;

  double write_amplification() const {
    if (host_pages_written == 0) {
      return 0.0;
    }
    return static_cast<double>(physical_pages_written) /
           static_cast<double>(host_pages_written);
  }
};

struct WearStats {
  uint32_t blocks = 0;
  uint32_t max_erase_count = 0;
  uint32_t min_erase_count = 0;
  double mean = 0.0;
  double variance = 0.0;
  double stddev = 0.0;

  uint32_t spread() const {
    return max_erase_count - min_erase_count;
  }
};

struct ValidationIssue {
  bool ok = true;
  const char* reason = "";
  uint32_t peb = kInvalidIndex;
  uint32_t page = kInvalidIndex;
  uint32_t lba = kInvalidIndex;
};

class Ftl {
 public:
  explicit Ftl(const Config& config) : config_(config) {
    validate_config();

    const uint64_t total_pages =
        static_cast<uint64_t>(config_.total_blocks) *
        static_cast<uint64_t>(config_.pages_per_block);
    if (total_pages >
        static_cast<uint64_t>(std::numeric_limits<size_t>::max() /
                              static_cast<size_t>(config_.page_size))) {
      throw std::invalid_argument("nand_ftl: address space is too large");
    }

    total_slots_ = static_cast<size_t>(total_pages);
    blocks_.resize(config_.total_blocks);
    page_state_.assign(total_slots_, PageState::Erased);
    page_lba_.assign(total_slots_, kInvalidIndex);
    page_data_.assign(total_slots_ * static_cast<size_t>(config_.page_size), 0U);
    l2p_.assign(config_.logical_pages, Mapping{});

    for (uint32_t peb = 0; peb < config_.total_blocks; ++peb) {
      blocks_[peb] = Block{};
    }

    for (uint32_t i = 0; i < config_.op_reserve_blocks; ++i) {
      const uint32_t peb = config_.total_blocks - 1U - i;
      blocks_[peb].op_reserved = true;
      op_spares_.insert(std::make_pair(0U, peb));
    }
    for (uint32_t peb = 0; peb < config_.total_blocks; ++peb) {
      if (!blocks_[peb].op_reserved) {
        free_pool_.insert(std::make_pair(0U, peb));
      }
    }
  }

  Status write(uint32_t lba, const void* data, size_t len) {
    if (lba >= config_.logical_pages || data == nullptr ||
        len != static_cast<size_t>(config_.page_size)) {
      return Status::InvalidArgument;
    }
    if (read_only_) {
      return Status::ReadOnly;
    }

    ++stats_.host_write_attempts;
    const auto* bytes = static_cast<const uint8_t*>(data);

    for (uint32_t attempt = 0; attempt < config_.max_write_retries; ++attempt) {
      const uint32_t peb = ensure_write_target();
      if (peb == kInvalidIndex) {
        return read_only_ ? Status::ReadOnly : Status::NoSpace;
      }
      const uint32_t page = blocks_[peb].write_cursor;
      const ProgramResult result = program_page(peb, page, lba, bytes,
                                                WriteSource::Host);
      if (result == ProgramResult::MediaFault) {
        retire_block(peb, BadReason::ProgramFault, true);
        if (read_only_) {
          return Status::ReadOnly;
        }
        continue;
      }
      if (result != ProgramResult::Ok) {
        return Status::MediaError;
      }

      commit_mapping(lba, peb, page);
      ++stats_.host_pages_written;
      ++host_seq_;
      maintenance();
      return Status::Ok;
    }
    return Status::MediaError;
  }

  Status read(uint32_t lba, void* out, size_t len) const {
    if (lba >= config_.logical_pages || out == nullptr ||
        len != static_cast<size_t>(config_.page_size)) {
      return Status::InvalidArgument;
    }
    const Mapping entry = l2p_[lba];
    if (entry.peb == kInvalidIndex) {
      return Status::NotFound;
    }
    if (entry.peb >= config_.total_blocks ||
        entry.page >= config_.pages_per_block) {
      return Status::MediaError;
    }
    const size_t slot = page_slot(entry.peb, entry.page);
    if (page_state_[slot] != PageState::Valid) {
      return Status::NotFound;
    }
    std::memcpy(out, page_data_.data() + slot * config_.page_size,
                static_cast<size_t>(config_.page_size));
    return Status::Ok;
  }

  Status trim(uint32_t lba) {
    if (lba >= config_.logical_pages) {
      return Status::InvalidArgument;
    }
    if (read_only_) {
      return Status::ReadOnly;
    }
    const Mapping entry = l2p_[lba];
    if (entry.peb == kInvalidIndex) {
      return Status::NotFound;
    }
    invalidate_mapping(lba);
    ++stats_.trims;
    return Status::Ok;
  }

  void set_fault_injector(FaultInjector injector) {
    fault_injector_ = std::move(injector);
  }

  void set_static_wl_enabled(bool enabled) {
    config_.enable_static_wl = enabled;
  }

  void set_gc_enabled(bool enabled) {
    config_.enable_gc = enabled;
  }

  bool validate() const {
    issue_ = ValidationIssue{};
    uint64_t total_valid_pages = 0;
    uint64_t mapped_pages = 0;

    for (uint32_t peb = 0; peb < config_.total_blocks; ++peb) {
      const Block& block = blocks_[peb];
      uint32_t valid = 0;
      uint32_t invalid = 0;
      uint32_t staged = 0;

      for (uint32_t page = 0; page < config_.pages_per_block; ++page) {
        const PageState state = page_state_[page_slot(peb, page)];
        if (state == PageState::Valid) {
          ++valid;
        } else if (state == PageState::Invalid) {
          ++invalid;
        } else if (state == PageState::Staged) {
          ++staged;
        }
      }

      if (valid != block.valid_pages) {
        return raise("block valid_pages counter mismatch", peb);
      }
      if (invalid != block.invalid_pages) {
        return raise("block invalid_pages counter mismatch", peb);
      }
      if (valid + invalid + staged != block.write_cursor) {
        return raise("block write cursor mismatch", peb);
      }
      if (staged != 0U) {
        return raise("leftover staged page", peb);
      }
      total_valid_pages += static_cast<uint64_t>(valid);

      if (block.state == PebState::Free) {
        if (block.write_cursor != 0U || block.valid_pages != 0U ||
            block.invalid_pages != 0U) {
          return raise("free block is not erased", peb);
        }
      } else if (block.state == PebState::Active) {
        if (block.write_cursor >= config_.pages_per_block) {
          return raise("active block has no free page", peb);
        }
      } else if (block.state == PebState::Full) {
        if (block.write_cursor != config_.pages_per_block) {
          return raise("full block is not full", peb);
        }
      } else if (block.state == PebState::Bad) {
        if (!read_only_ && valid != 0U) {
          return raise("bad block still owns valid pages", peb);
        }
      } else {
        return raise("invalid PEB state", peb);
      }

      for (uint32_t page = 0; page < config_.pages_per_block; ++page) {
        const size_t slot = page_slot(peb, page);
        if (page_state_[slot] != PageState::Valid) {
          continue;
        }
        const uint32_t lba = page_lba_[slot];
        if (lba >= config_.logical_pages) {
          return raise("valid page has no logical owner", peb, page);
        }
        const Mapping reverse = l2p_[lba];
        if (reverse.peb != peb || reverse.page != page) {
          return raise("valid page is not reachable from L2P", peb, page, lba);
        }
        if (block.state == PebState::Bad && !read_only_) {
          return raise("valid page on retired block outside read-only mode",
                       peb, page, lba);
        }
      }
    }

    for (uint32_t lba = 0; lba < config_.logical_pages; ++lba) {
      const Mapping entry = l2p_[lba];
      if (entry.peb == kInvalidIndex) {
        continue;
      }
      if (entry.peb >= config_.total_blocks ||
          entry.page >= config_.pages_per_block) {
        return raise("L2P entry is out of range", entry.peb, entry.page, lba);
      }
      const size_t slot = page_slot(entry.peb, entry.page);
      if (page_state_[slot] != PageState::Valid) {
        return raise("L2P entry does not point to a valid page", entry.peb,
                     entry.page, lba);
      }
      if (page_lba_[slot] != lba) {
        return raise("page owner disagrees with L2P", entry.peb, entry.page,
                     lba);
      }
      const Block& block = blocks_[entry.peb];
      if (block.state == PebState::Free) {
        return raise("L2P entry points into a free block", entry.peb,
                     entry.page, lba);
      }
      if (block.state == PebState::Bad && !read_only_) {
        return raise("L2P entry points into a retired block", entry.peb,
                     entry.page, lba);
      }
      ++mapped_pages;
    }

    if (mapped_pages != total_valid_pages) {
      return raise("mapped page count differs from valid page count");
    }

    uint64_t free_count = 0;
    for (const auto& item : free_pool_) {
      const uint32_t peb = item.second;
      if (peb >= config_.total_blocks) {
        return raise("free pool contains an invalid PEB", peb);
      }
      const Block& block = blocks_[peb];
      if (block.state != PebState::Free || block.op_reserved ||
          block.erase_count != item.first) {
        return raise("free pool metadata mismatch", peb);
      }
      if (op_spares_.find(item) != op_spares_.end()) {
        return raise("block present in both free and OP pools", peb);
      }
      ++free_count;
    }

    for (const auto& item : op_spares_) {
      const uint32_t peb = item.second;
      if (peb >= config_.total_blocks) {
        return raise("OP pool contains an invalid PEB", peb);
      }
      const Block& block = blocks_[peb];
      if (block.state != PebState::Free || !block.op_reserved ||
          block.erase_count != item.first) {
        return raise("OP pool metadata mismatch", peb);
      }
      if (free_pool_.find(item) != free_pool_.end()) {
        return raise("block present in both OP and free pools", peb);
      }
    }

    for (const uint32_t peb : open_blocks_) {
      if (peb >= config_.total_blocks) {
        return raise("open set contains an invalid PEB", peb);
      }
      const Block& block = blocks_[peb];
      if (block.state != PebState::Active ||
          block.write_cursor >= config_.pages_per_block ||
          block.valid_pages + block.invalid_pages != block.write_cursor) {
        return raise("open block metadata mismatch", peb);
      }
    }

    if (free_count + op_spares_.size() + open_blocks_.size() >
        static_cast<size_t>(config_.total_blocks)) {
      return raise("pool sizes exceed the physical block count");
    }

    return true;
  }

  const ValidationIssue& validation_issue() const {
    return issue_;
  }

  bool is_read_only() const {
    return read_only_;
  }

  const Config& config() const {
    return config_;
  }

  uint32_t total_blocks() const {
    return config_.total_blocks;
  }

  uint32_t pages_per_block() const {
    return config_.pages_per_block;
  }

  uint32_t page_size() const {
    return config_.page_size;
  }

  uint32_t logical_pages() const {
    return config_.logical_pages;
  }

  const Stats& stats() const {
    return stats_;
  }

  double write_amplification() const {
    return stats_.write_amplification();
  }

  const Block& block(uint32_t peb) const {
    return blocks_.at(peb);
  }

  Mapping mapping(uint32_t lba) const {
    if (static_cast<size_t>(lba) >= l2p_.size()) {
      return Mapping{};
    }
    return l2p_[lba];
  }

  PageState page_state(uint32_t peb, uint32_t page) const {
    if (peb >= config_.total_blocks || page >= config_.pages_per_block) {
      return PageState::Erased;
    }
    return page_state_[page_slot(peb, page)];
  }

  uint32_t page_lba(uint32_t peb, uint32_t page) const {
    if (peb >= config_.total_blocks || page >= config_.pages_per_block) {
      return kInvalidIndex;
    }
    return page_lba_[page_slot(peb, page)];
  }

  const std::vector<BbtEntry>& bad_block_table() const {
    return bbt_;
  }

  const std::vector<BbtEntry>& bbt() const {
    return bbt_;
  }

  uint32_t free_block_count() const {
    return static_cast<uint32_t>(free_pool_.size());
  }

  uint32_t op_spare_count() const {
    return static_cast<uint32_t>(op_spares_.size());
  }

  uint32_t bad_block_count() const {
    return static_cast<uint32_t>(bbt_.size());
  }

  uint32_t open_block_count() const {
    return static_cast<uint32_t>(open_blocks_.size());
  }

  uint32_t max_managed_erase_count() const {
    bool any = false;
    uint32_t maximum = 0;
    for (uint32_t peb = 0; peb < config_.total_blocks; ++peb) {
      const Block& block = blocks_[peb];
      if (block.state == PebState::Bad || block.op_reserved) {
        continue;
      }
      if (!any || block.erase_count > maximum) {
        maximum = block.erase_count;
        any = true;
      }
    }
    return any ? maximum : 0U;
  }

  uint32_t min_cold_data_erase_count() const {
    bool any = false;
    uint32_t minimum = 0;
    for (uint32_t peb = 0; peb < config_.total_blocks; ++peb) {
      const Block& block = blocks_[peb];
      if (!is_cold_data_candidate(block)) {
        continue;
      }
      if (!any || block.erase_count < minimum) {
        minimum = block.erase_count;
        any = true;
      }
    }
    return any ? minimum : kInvalidIndex;
  }

  WearStats wear_stats(bool include_op_reserve = false,
                       bool data_blocks_only = false) const {
    std::vector<uint32_t> values;
    for (uint32_t peb = 0; peb < config_.total_blocks; ++peb) {
      const Block& block = blocks_[peb];
      if (block.state == PebState::Bad) {
        continue;
      }
      if (!include_op_reserve && block.op_reserved) {
        continue;
      }
      if (data_blocks_only && block.valid_pages == 0U) {
        continue;
      }
      values.push_back(block.erase_count);
    }

    WearStats result;
    if (values.empty()) {
      return result;
    }

    uint32_t minimum = values[0];
    uint32_t maximum = values[0];
    double sum = 0.0;
    for (const uint32_t value : values) {
      minimum = std::min(minimum, value);
      maximum = std::max(maximum, value);
      sum += static_cast<double>(value);
    }

    const double count = static_cast<double>(values.size());
    const double mean = sum / count;
    double squared = 0.0;
    for (const uint32_t value : values) {
      const double delta = static_cast<double>(value) - mean;
      squared += delta * delta;
    }

    result.blocks = static_cast<uint32_t>(values.size());
    result.max_erase_count = maximum;
    result.min_erase_count = minimum;
    result.mean = mean;
    result.variance = squared / count;
    result.stddev = std::sqrt(result.variance);
    return result;
  }

  uint32_t wear_spread() const {
    return wear_stats().spread();
  }

 private:
  enum class ProgramResult : uint8_t {
    Ok = 0,
    MediaFault,
    InvalidState,
  };

  void validate_config() {
    if (config_.total_blocks == 0U || config_.pages_per_block == 0U ||
        config_.page_size == 0U) {
      throw std::invalid_argument("nand_ftl: geometry must be non-zero");
    }
    if (config_.op_reserve_blocks >= config_.total_blocks) {
      throw std::invalid_argument("nand_ftl: OP reserve leaves no data blocks");
    }
    if (config_.max_pe_cycles == 0U) {
      throw std::invalid_argument("nand_ftl: max_pe_cycles must be non-zero");
    }
    if (config_.max_write_retries == 0U) {
      throw std::invalid_argument("nand_ftl: max_write_retries must be non-zero");
    }

    const uint64_t usable_blocks =
        static_cast<uint64_t>(config_.total_blocks - config_.op_reserve_blocks);
    const uint64_t usable_pages =
        usable_blocks * static_cast<uint64_t>(config_.pages_per_block);
    if (config_.logical_pages == 0U) {
      if (usable_pages > std::numeric_limits<uint32_t>::max()) {
        throw std::invalid_argument("nand_ftl: logical page count is too large");
      }
      config_.logical_pages =
          static_cast<uint32_t>(usable_pages - (usable_pages / 4U));
    }
    if (config_.logical_pages == 0U ||
        static_cast<uint64_t>(config_.logical_pages) > usable_pages) {
      throw std::invalid_argument(
          "nand_ftl: logical_pages exceeds usable capacity");
    }
    if (config_.gc_low_watermark_blocks == 0U) {
      config_.gc_low_watermark_blocks = 1U;
    }
    if (config_.gc_low_watermark_blocks >
        config_.total_blocks - config_.op_reserve_blocks) {
      config_.gc_low_watermark_blocks =
          config_.total_blocks - config_.op_reserve_blocks;
    }
  }

  size_t page_slot(uint32_t peb, uint32_t page) const {
    return static_cast<size_t>(peb) *
               static_cast<size_t>(config_.pages_per_block) +
           static_cast<size_t>(page);
  }

  const uint8_t* page_data_ptr(uint32_t peb, uint32_t page) const {
    return page_data_.data() +
           page_slot(peb, page) * static_cast<size_t>(config_.page_size);
  }

  uint8_t* page_data_ptr(uint32_t peb, uint32_t page) {
    return page_data_.data() +
           page_slot(peb, page) * static_cast<size_t>(config_.page_size);
  }

  bool raise(const char* reason, uint32_t peb = kInvalidIndex,
             uint32_t page = kInvalidIndex,
             uint32_t lba = kInvalidIndex) const {
    issue_.ok = false;
    issue_.reason = reason;
    issue_.peb = peb;
    issue_.page = page;
    issue_.lba = lba;
    return false;
  }

  void reset_block_pages(uint32_t peb) {
    Block& block = blocks_[peb];
    for (uint32_t page = 0; page < config_.pages_per_block; ++page) {
      const size_t slot = page_slot(peb, page);
      page_state_[slot] = PageState::Erased;
      page_lba_[slot] = kInvalidIndex;
    }
    block.write_cursor = 0U;
    block.valid_pages = 0U;
    block.invalid_pages = 0U;
  }

  void remove_from_pools(uint32_t peb) {
    Block& block = blocks_[peb];
    open_blocks_.erase(peb);
    if (block.op_reserved) {
      op_spares_.erase(std::make_pair(block.erase_count, peb));
      block.op_reserved = false;
    } else {
      free_pool_.erase(std::make_pair(block.erase_count, peb));
    }
  }

  uint32_t allocate_normal_block(bool highest_wear) {
    if (free_pool_.empty()) {
      return kInvalidIndex;
    }
    auto it = highest_wear ? std::prev(free_pool_.end()) : free_pool_.begin();
    const uint32_t peb = it->second;
    free_pool_.erase(it);

    Block& block = blocks_[peb];
    block.op_reserved = false;
    block.state = PebState::Active;
    reset_block_pages(peb);
    open_blocks_.insert(peb);
    return peb;
  }

  uint32_t take_op_spare() {
    if (op_spares_.empty()) {
      return kInvalidIndex;
    }
    auto it = op_spares_.begin();
    const uint32_t peb = it->second;
    op_spares_.erase(it);

    Block& block = blocks_[peb];
    block.op_reserved = false;
    block.state = PebState::Active;
    reset_block_pages(peb);
    ++stats_.op_spares_used;
    return peb;
  }

  ProgramResult program_page(uint32_t peb, uint32_t page, uint32_t lba,
                             const uint8_t* data, WriteSource source) {
    Block& block = blocks_[peb];
    if (block.state != PebState::Active ||
        page != block.write_cursor ||
        page >= config_.pages_per_block) {
      return ProgramResult::InvalidState;
    }
    const size_t slot = page_slot(peb, page);
    if (page_state_[slot] != PageState::Erased) {
      return ProgramResult::InvalidState;
    }

    if (fault_injector_) {
      const FaultEvent event{FaultOp::Program, source, peb, page};
      if (fault_injector_(event)) {
        ++stats_.program_faults;
        if (source == WriteSource::Host) {
          ++stats_.host_write_faults;
        }
        return ProgramResult::MediaFault;
      }
    }

    std::memcpy(page_data_ptr(peb, page), data,
                static_cast<size_t>(config_.page_size));
    page_state_[slot] = PageState::Staged;
    page_lba_[slot] = lba;
    ++block.write_cursor;
    block.last_write_seq = ++program_seq_;
    ++stats_.physical_pages_written;
    if (source != WriteSource::Host) {
      ++stats_.internal_pages_written;
    }

    if (block.write_cursor == config_.pages_per_block) {
      block.state = PebState::Full;
      open_blocks_.erase(peb);
    }
    return ProgramResult::Ok;
  }

  void commit_mapping(uint32_t lba, uint32_t peb, uint32_t page) {
    Mapping& entry = l2p_[lba];
    if (entry.peb == peb && entry.page == page) {
      return;
    }

    if (entry.peb != kInvalidIndex) {
      Block& old_block = blocks_[entry.peb];
      const size_t old_slot = page_slot(entry.peb, entry.page);
      if (page_state_[old_slot] == PageState::Valid) {
        page_state_[old_slot] = PageState::Invalid;
        page_lba_[old_slot] = kInvalidIndex;
        if (old_block.valid_pages > 0U) {
          --old_block.valid_pages;
        }
        ++old_block.invalid_pages;
      }
    }

    const size_t new_slot = page_slot(peb, page);
    page_state_[new_slot] = PageState::Valid;
    ++blocks_[peb].valid_pages;
    entry.peb = peb;
    entry.page = page;
  }

  uint32_t commit_staged(uint32_t peb) {
    uint32_t committed = 0;
    for (uint32_t page = 0; page < blocks_[peb].write_cursor; ++page) {
      const size_t slot = page_slot(peb, page);
      if (page_state_[slot] != PageState::Staged) {
        continue;
      }
      const uint32_t lba = page_lba_[slot];
      commit_mapping(lba, peb, page);
      ++committed;
    }
    return committed;
  }

  void discard_staged(uint32_t peb) {
    Block& block = blocks_[peb];
    for (uint32_t page = 0; page < block.write_cursor; ++page) {
      const size_t slot = page_slot(peb, page);
      if (page_state_[slot] == PageState::Staged) {
        page_state_[slot] = PageState::Invalid;
        page_lba_[slot] = kInvalidIndex;
        ++block.invalid_pages;
      }
    }
  }

  void invalidate_mapping(uint32_t lba) {
    const Mapping entry = l2p_[lba];
    if (entry.peb == kInvalidIndex) {
      return;
    }
    Block& block = blocks_[entry.peb];
    const size_t slot = page_slot(entry.peb, entry.page);
    if (page_state_[slot] == PageState::Valid) {
      page_state_[slot] = PageState::Invalid;
      page_lba_[slot] = kInvalidIndex;
      if (block.valid_pages > 0U) {
        --block.valid_pages;
      }
      ++block.invalid_pages;
    }
    l2p_[lba] = Mapping{};
  }

  void add_open_if_partial(uint32_t peb) {
    const Block& block = blocks_[peb];
    if (block.state == PebState::Active &&
        block.write_cursor < config_.pages_per_block) {
      open_blocks_.insert(peb);
    }
  }

  uint32_t select_open_block() const {
    uint32_t best = kInvalidIndex;
    uint32_t best_cursor = 0;
    for (const uint32_t peb : open_blocks_) {
      const Block& block = blocks_[peb];
      if (block.state != PebState::Active ||
          block.write_cursor >= config_.pages_per_block) {
        continue;
      }
      if (best == kInvalidIndex || block.write_cursor > best_cursor ||
          (block.write_cursor == best_cursor && peb < best)) {
        best = peb;
        best_cursor = block.write_cursor;
      }
    }
    return best;
  }

  uint32_t ensure_write_target() {
    if (read_only_) {
      return kInvalidIndex;
    }

    uint32_t peb = select_open_block();
    if (peb != kInvalidIndex) {
      return peb;
    }

    if (config_.enable_gc &&
        free_block_count() <= config_.gc_low_watermark_blocks) {
      (void)gc_step();
      if (read_only_) {
        return kInvalidIndex;
      }
      peb = select_open_block();
      if (peb != kInvalidIndex) {
        return peb;
      }
    }

    if (!free_pool_.empty()) {
      const uint32_t allocated = allocate_normal_block(false);
      check_safety();
      return read_only_ ? kInvalidIndex : allocated;
    }

    if (config_.enable_gc && gc_step()) {
      if (read_only_) {
        return kInvalidIndex;
      }
      peb = select_open_block();
      if (peb != kInvalidIndex) {
        return peb;
      }
      if (!free_pool_.empty()) {
        const uint32_t allocated = allocate_normal_block(false);
        check_safety();
        return read_only_ ? kInvalidIndex : allocated;
      }
    }
    return kInvalidIndex;
  }

  bool erase_physical(uint32_t peb, WriteSource source) {
    Block& block = blocks_[peb];
    if (block.valid_pages != 0U) {
      return false;
    }

    if (fault_injector_) {
      const FaultEvent event{FaultOp::Erase, source, peb, kInvalidIndex};
      if (fault_injector_(event)) {
        ++stats_.erase_faults;
        retire_block(peb, BadReason::EraseFault, false);
        return false;
      }
    }

    ++block.erase_count;
    ++stats_.erase_operations;
    reset_block_pages(peb);

    if (block.erase_count >= config_.max_pe_cycles) {
      retire_block(peb, BadReason::WearOut, false);
      return false;
    }

    block.state = PebState::Free;
    block.op_reserved = false;
    free_pool_.insert(std::make_pair(block.erase_count, peb));
    return true;
  }

  void retire_block(uint32_t peb, BadReason reason, bool try_rescue) {
    if (peb >= config_.total_blocks) {
      return;
    }
    Block& block = blocks_[peb];
    if (block.state == PebState::Bad) {
      return;
    }

    discard_staged(peb);
    remove_from_pools(peb);
    block.state = PebState::Bad;
    ++stats_.bad_blocks;
    bbt_.push_back(BbtEntry{peb, block.erase_count, reason, ++program_seq_});

    if (!try_rescue || block.valid_pages == 0U || read_only_) {
      check_safety();
      return;
    }

    std::vector<uint32_t> pages;
    pages.reserve(block.valid_pages);
    for (uint32_t page = 0; page < block.write_cursor; ++page) {
      if (page_state_[page_slot(peb, page)] == PageState::Valid) {
        pages.push_back(page);
      }
    }
    if (pages.empty()) {
      check_safety();
      return;
    }

    while (!op_spares_.empty()) {
      const uint32_t spare = take_op_spare();
      if (spare == kInvalidIndex) {
        break;
      }

      bool copied = true;
      for (const uint32_t source_page : pages) {
        const size_t source_slot = page_slot(peb, source_page);
        const uint32_t lba = page_lba_[source_slot];
        const uint32_t destination_page = blocks_[spare].write_cursor;
        if (program_page(spare, destination_page, lba,
                         page_data_ptr(peb, source_page),
                         WriteSource::Rescue) != ProgramResult::Ok) {
          copied = false;
          break;
        }
      }

      if (copied) {
        (void)commit_staged(spare);
        stats_.rescued_pages +=
            static_cast<uint64_t>(pages.size());
        add_open_if_partial(spare);
        check_safety();
        return;
      }

      discard_staged(spare);
      retire_block(spare, BadReason::ProgramFault, false);
      if (read_only_) {
        return;
      }
    }

    ++stats_.rescue_failures;
    enter_read_only();
  }

  bool copy_valid_pages(uint32_t source, uint32_t destination,
                        WriteSource source_kind) {
    Block& source_block = blocks_[source];
    for (uint32_t page = 0; page < source_block.write_cursor; ++page) {
      const size_t source_slot = page_slot(source, page);
      if (page_state_[source_slot] != PageState::Valid) {
        continue;
      }
      const uint32_t destination_page = blocks_[destination].write_cursor;
      if (destination_page >= config_.pages_per_block) {
        return false;
      }
      if (program_page(destination, destination_page,
                       page_lba_[source_slot], page_data_ptr(source, page),
                       source_kind) != ProgramResult::Ok) {
        return false;
      }
    }
    return true;
  }

  uint32_t select_gc_victim() const {
    uint32_t best = kInvalidIndex;
    double best_score = -1.0;
    const double max_pe = static_cast<double>(config_.max_pe_cycles);

    for (uint32_t peb = 0; peb < config_.total_blocks; ++peb) {
      const Block& block = blocks_[peb];
      if (block.state != PebState::Full || block.invalid_pages == 0U) {
        continue;
      }
      const uint64_t age =
          program_seq_ >= block.last_write_seq
              ? program_seq_ - block.last_write_seq
              : 0U;
      const double benefit =
          static_cast<double>(block.invalid_pages) *
          (1.0 + static_cast<double>(age) / 1024.0);
      const double cost = static_cast<double>(block.valid_pages) + 1.0;
      const double wear =
          static_cast<double>(block.erase_count) / max_pe;
      const double score =
          (benefit / cost) * (1.0 + config_.gc_wear_penalty * wear);

      if (best == kInvalidIndex || score > best_score ||
          (score == best_score && peb < best)) {
        best = peb;
        best_score = score;
      }
    }
    return best;
  }

  uint32_t select_empty_full_block() const {
    for (uint32_t peb = 0; peb < config_.total_blocks; ++peb) {
      const Block& block = blocks_[peb];
      if (block.state == PebState::Full && block.valid_pages == 0U &&
          block.invalid_pages > 0U) {
        return peb;
      }
    }
    return kInvalidIndex;
  }

  bool gc_step() {
    if (read_only_ || !config_.enable_gc) {
      return false;
    }

    if (free_pool_.empty()) {
      const uint32_t empty = select_empty_full_block();
      if (empty != kInvalidIndex) {
        const bool erased = erase_physical(empty, WriteSource::Gc);
        if (erased) {
          ++stats_.gc_runs;
        }
        check_safety();
        return erased;
      }
    }

    const uint32_t victim = select_gc_victim();
    if (victim == kInvalidIndex) {
      return false;
    }

    const uint32_t valid_pages = blocks_[victim].valid_pages;
    if (valid_pages == 0U) {
      const bool erased = erase_physical(victim, WriteSource::Gc);
      if (erased) {
        ++stats_.gc_runs;
      }
      check_safety();
      return erased;
    }

    if (free_pool_.empty()) {
      return false;
    }
    const uint32_t destination = allocate_normal_block(false);
    if (destination == kInvalidIndex) {
      return false;
    }

    if (!copy_valid_pages(victim, destination, WriteSource::Gc)) {
      retire_block(destination, BadReason::ProgramFault, false);
      return false;
    }
    (void)commit_staged(destination);
    stats_.gc_pages_copied += static_cast<uint64_t>(valid_pages);

    const bool erased = erase_physical(victim, WriteSource::Gc);
    add_open_if_partial(destination);
    ++stats_.gc_runs;
    check_safety();
    return erased;
  }

  uint32_t select_cold_data_block() const {
    uint32_t best = kInvalidIndex;
    uint32_t best_erase = 0;
    for (uint32_t peb = 0; peb < config_.total_blocks; ++peb) {
      const Block& block = blocks_[peb];
      if (!is_cold_data_candidate(block)) {
        continue;
      }
      if (best == kInvalidIndex || block.erase_count < best_erase ||
          (block.erase_count == best_erase && peb < best)) {
        best = peb;
        best_erase = block.erase_count;
      }
    }
    return best;
  }

  bool is_cold_data_candidate(const Block& block) const {
    if (block.state != PebState::Full || block.valid_pages == 0U) {
      return false;
    }
    const uint64_t age =
        program_seq_ >= block.last_write_seq
            ? program_seq_ - block.last_write_seq
            : 0U;
    return age >= static_cast<uint64_t>(config_.wl_min_age_ops);
  }

  bool static_wl_step() {
    if (read_only_ || !config_.enable_static_wl) {
      return false;
    }
    if (host_seq_ - last_wl_seq_ <
        static_cast<uint64_t>(config_.wl_cooldown_ops)) {
      return false;
    }

    const uint32_t maximum = max_managed_erase_count();
    const uint32_t source = select_cold_data_block();
    if (source == kInvalidIndex) {
      return false;
    }

    const uint32_t source_erase = blocks_[source].erase_count;
    if (static_cast<uint64_t>(maximum) <=
        static_cast<uint64_t>(source_erase) +
            static_cast<uint64_t>(config_.wear_delta_threshold)) {
      return false;
    }
    if (free_pool_.empty()) {
      return false;
    }

    auto destination_it = std::prev(free_pool_.end());
    const uint32_t destination = destination_it->second;
    const uint32_t destination_erase = blocks_[destination].erase_count;
    const uint64_t required =
        static_cast<uint64_t>(source_erase) +
        static_cast<uint64_t>(config_.wl_min_improvement);
    if (static_cast<uint64_t>(destination_erase) < required ||
        destination_erase <= source_erase) {
      return false;
    }

    const uint32_t moved_pages = blocks_[source].valid_pages;
    free_pool_.erase(destination_it);
    Block& destination_block = blocks_[destination];
    destination_block.op_reserved = false;
    destination_block.state = PebState::Active;
    reset_block_pages(destination);

    if (!copy_valid_pages(source, destination, WriteSource::StaticWl)) {
      retire_block(destination, BadReason::ProgramFault, false);
      return false;
    }
    (void)commit_staged(destination);
    stats_.static_wl_pages_moved +=
        static_cast<uint64_t>(moved_pages);

    const bool erased = erase_physical(source, WriteSource::StaticWl);
    add_open_if_partial(destination);
    ++stats_.static_wl_runs;
    last_wl_seq_ = host_seq_;
    check_safety();
    return erased;
  }

  void maintenance() {
    if (read_only_) {
      return;
    }
    (void)static_wl_step();

    if (config_.enable_gc &&
        free_block_count() <= config_.gc_low_watermark_blocks &&
        select_open_block() == kInvalidIndex) {
      (void)gc_step();
    }
  }

  void check_safety() {
    if (read_only_) {
      return;
    }
    const uint64_t healthy =
        static_cast<uint64_t>(free_pool_.size()) +
        static_cast<uint64_t>(op_spares_.size());
    if (healthy < static_cast<uint64_t>(config_.readonly_safety_blocks)) {
      enter_read_only();
    }
  }

  void enter_read_only() {
    if (!read_only_) {
      read_only_ = true;
      ++stats_.read_only_events;
    }
  }

  Config config_;
  size_t total_slots_ = 0;
  std::vector<Block> blocks_;
  std::vector<PageState> page_state_;
  std::vector<uint32_t> page_lba_;
  std::vector<uint8_t> page_data_;
  std::vector<Mapping> l2p_;

  std::set<std::pair<uint32_t, uint32_t>> free_pool_;
  std::set<std::pair<uint32_t, uint32_t>> op_spares_;
  std::set<uint32_t> open_blocks_;
  std::vector<BbtEntry> bbt_;

  Stats stats_;
  uint64_t program_seq_ = 0;
  uint64_t host_seq_ = 0;
  uint64_t last_wl_seq_ = 0;
  bool read_only_ = false;
  FaultInjector fault_injector_;
  mutable ValidationIssue issue_;
};

}  // namespace nand_ftl

#endif  // NAND_FTL_FTL_HPP
