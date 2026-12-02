#pragma once

#include "mvcc/visibility.hpp"

#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace mvcc {

struct TupleVersion {
  std::uint64_t version_id = 0;
  std::uint64_t row_id = 0;
  TupleHeader header;
  std::vector<std::string> values;

  // Stable logical ctid successor and a non-owning pointer to the same
  // version.  The weak pointer makes broken/expired HOT links observable
  // instead of producing a dangling raw pointer.
  std::uint64_t next_version_id = 0;
  std::weak_ptr<TupleVersion> next;
  bool hot_link = false;
};

using TupleVersionPtr = std::shared_ptr<TupleVersion>;

struct ChainTrace {
  std::vector<std::uint64_t> visited_version_ids;
  std::vector<std::uint64_t> hot_link_source_ids;
  bool cycle_detected = false;
  bool broken_link = false;
};

struct ChainLookup {
  TupleVersionPtr version;
  ChainTrace trace;
};

// Ordered in-memory heap.  The engine serializes access; the chain helpers
// additionally use weak pointers and visited-set cycle protection.
class TupleStore {
 public:
  TupleVersionPtr create_version(std::uint64_t row_id, TupleHeader header,
                                std::vector<std::string> values);

  std::uint64_t add_row(std::uint64_t requested_row_id, TupleHeader header,
                        std::vector<std::string> values);

  TupleVersionPtr version(std::uint64_t version_id) const;
  TupleVersionPtr row_root(std::uint64_t row_id) const;
  std::vector<std::uint64_t> row_ids() const;
  std::vector<std::uint64_t> chain_version_ids(std::uint64_t row_id) const;
  std::vector<std::uint64_t> all_version_ids() const;
  std::size_t version_count() const;

  void link_update(std::uint64_t old_version_id,
                   std::uint64_t new_version_id, bool hot);
  void erase_version(std::uint64_t version_id);
  void repair_all_chains();

 private:
  void repair_chain(std::uint64_t row_id);

  std::uint64_t next_version_id_ = 1;
  std::uint64_t next_row_id_ = 1;
  std::unordered_map<std::uint64_t, TupleVersionPtr> versions_;
  std::map<std::uint64_t, std::vector<std::uint64_t>> row_chains_;
};

ChainLookup find_visible_version(const TupleStore& store,
                                std::uint64_t root_version_id,
                                const VisibilityContext& context);

ChainTrace trace_update_chain(const TupleStore& store,
                               std::uint64_t start_version_id,
                               std::uint64_t max_steps = 1'000'000);

}  // namespace mvcc
