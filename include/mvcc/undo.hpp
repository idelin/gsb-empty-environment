#ifndef MVCC_UNDO_HPP
#define MVCC_UNDO_HPP

#include "mvcc/types.hpp"

#include <cstdint>
#include <map>
#include <memory>
#include <vector>

namespace mvcc {

enum class UndoKind : std::uint8_t {
  Insert = 0,
  Update = 1,
  DeleteMark = 2,
};

// One column delta stored by an Update undo record: the old value that must be
// restored when walking the roll chain backwards.
struct ColumnChange {
  ColumnIndex column = 0;
  Field old_value;
};

// Hidden columns of the row version that existed immediately before the
// modification described by an undo record.
struct VersionMeta {
  TrxId trx_id = 0;
  bool delete_mark = false;
  RollPtr roll_ptr = kNullRollPtr;
};

// One undo log record. Its address is a RollPtr and is referenced by the
// DB_ROLL_PTR hidden column of the version it produced.
struct UndoRecord {
  RollPtr ptr = kNullRollPtr;
  UndoKind kind = UndoKind::Insert;
  TrxId trx_id = 0;
  TrxNo trx_no = 0;  // Assigned at commit; 0 while the owning trx is active.
  std::string table_name;
  PrimaryKey pk = 0;

  // Insert records for a true row birth have has_before == false. An Insert
  // that re-uses a still-delete-marked key bridges onto the old chain and
  // therefore carries the previous (delete-marked) version image.
  bool has_before = false;
  VersionMeta before_meta;
  Row before_row;

  // Update deltas (old column values). DeleteMark records change no columns.
  std::vector<ColumnChange> changes;
};

struct UndoSlot {
  bool in_use = false;
  UndoRecord record;
};

// A fixed-capacity undo page. Pages are erased (recycled) once every slot is
// free; page ids are never reused so stale roll pointers fail cleanly.
class UndoPage {
 public:
  UndoPage(PageId page_id, std::uint32_t capacity);

  PageId id() const noexcept { return page_id_; }
  std::uint32_t capacity() const noexcept { return capacity_; }
  std::uint32_t usedCount() const;
  bool empty() const;
  std::vector<UndoSlot>& slots() noexcept { return slots_; }
  const std::vector<UndoSlot>& slots() const noexcept { return slots_; }

 private:
  PageId page_id_;
  std::uint32_t capacity_;
  std::vector<UndoSlot> slots_;
};

// In-memory undo space: a collection of undo pages with allocation, lookup,
// record release and whole-page recycling counters.
class UndoSpace {
 public:
  explicit UndoSpace(std::uint32_t records_per_page = 16);

  RollPtr allocate(UndoRecord record);
  const UndoRecord* get(RollPtr ptr) const;
  UndoRecord* getMutable(RollPtr ptr);

  // Marks the slot free and recycles (erases) the page when it becomes empty.
  // Returns true when the record existed and was released.
  bool freeRecord(RollPtr ptr);

  // Rewrites every before_meta.roll_ptr equal to old_ptr (used when a pure
  // Insert undo is released at commit and the chain end becomes a sentinel).
  void rewritePointer(RollPtr old_ptr, RollPtr new_ptr);

  std::size_t pageCount() const;
  std::size_t recordCount() const;
  std::uint64_t pagesAllocated() const noexcept { return pages_allocated_; }
  std::uint64_t pagesRecycled() const noexcept { return pages_recycled_; }
  std::uint64_t recordsAllocated() const noexcept { return records_allocated_; }
  std::uint64_t recordsFreed() const noexcept { return records_freed_; }

  void clear();

 private:
  UndoPage* findPage(RollPtr ptr);
  const UndoPage* findPage(RollPtr ptr) const;

  std::uint32_t capacity_;
  PageId next_page_id_ = 1;
  std::map<PageId, std::unique_ptr<UndoPage>> pages_;
  std::uint64_t pages_allocated_ = 0;
  std::uint64_t pages_recycled_ = 0;
  std::uint64_t records_allocated_ = 0;
  std::uint64_t records_freed_ = 0;
};

}  // namespace mvcc

#endif  // MVCC_UNDO_HPP
