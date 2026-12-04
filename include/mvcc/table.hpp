#ifndef MVCC_TABLE_HPP
#define MVCC_TABLE_HPP

#include "mvcc/types.hpp"

#include <cstdint>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace mvcc {

// A clustered-index row version: the live record stored in the table's primary
// key B-tree. DB_TRX_ID and DB_ROLL_PTR are the two hidden columns.
struct Version {
  TrxId trx_id = 0;  // DB_TRX_ID of the transaction that last modified it
  bool delete_mark = false;
  Row data;
  RollPtr roll_ptr = kNullRollPtr;  // DB_ROLL_PTR -> undo record of that modify
};

// One secondary-index entry. Entries are kept current for the latest head and
// are delete-marked together with the clustered record; stale marked entries
// survive until Purge proves no old ReadView can reach them.
struct SecRecord {
  std::uint64_t id = 0;
  Field index_key;
  PrimaryKey pk = 0;
  TrxId trx_id = 0;
  bool delete_mark = false;
  TrxId mark_trx = 0;
};

// Secondary index over one schema column, maintained as id-keyed records plus
// ordered lookup maps (zero third-party dependencies).
class SecondaryIndex {
 public:
  SecondaryIndex(std::string name, ColumnIndex column);

  const std::string& name() const noexcept { return name_; }
  ColumnIndex column() const noexcept { return column_; }

  std::uint64_t insert(Field key, PrimaryKey pk, TrxId trx_id);
  void eraseId(std::uint64_t id);

  // Re-insert a record with its original id (transaction rollback support).
  void restore(const SecRecord& record);

  std::vector<SecRecord> lookup(const Field& key) const;
  std::vector<SecRecord> recordsForPk(PrimaryKey pk) const;
  std::vector<SecRecord> allRecords() const;
  std::vector<SecRecord> liveRecordsForPk(PrimaryKey pk) const;
  std::vector<SecRecord> eraseLiveForPk(PrimaryKey pk);
  std::vector<SecRecord> markDeleteForPk(PrimaryKey pk, TrxId mark_trx);
  std::size_t eraseByPk(PrimaryKey pk);
  std::size_t eraseMarkedByPkAndTrx(PrimaryKey pk, TrxId mark_trx);

  std::size_t size() const noexcept { return records_.size(); }
  bool containsId(std::uint64_t id) const;

 private:
  std::string name_;
  ColumnIndex column_;
  std::uint64_t next_id_ = 1;
  std::map<std::uint64_t, SecRecord> records_;
  std::map<Field, std::set<std::uint64_t>> by_key_;
  std::map<PrimaryKey, std::set<std::uint64_t>> by_pk_;
};

// A table: clustered primary-key heads plus its secondary indexes.
class Table {
 public:
  Table(std::string name, Schema schema, std::vector<IndexSpec> indexes);

  const std::string& name() const noexcept { return name_; }
  const Schema& schema() const noexcept { return schema_; }
  const std::vector<std::unique_ptr<SecondaryIndex>>& indexes() const noexcept {
    return indexes_;
  }

  SecondaryIndex* index(const std::string& name);
  const SecondaryIndex* index(const std::string& name) const;

  bool hasKey(PrimaryKey pk) const;
  Version* head(PrimaryKey pk);
  const Version* head(PrimaryKey pk) const;
  std::map<PrimaryKey, Version>& heads() noexcept { return heads_; }
  const std::map<PrimaryKey, Version>& heads() const noexcept { return heads_; }

  // Add one live entry per secondary index for the given row.
  std::vector<std::uint64_t> addIndexEntries(PrimaryKey pk, const Row& row,
                                             TrxId trx_id);

  // Replace the live secondary entries of pk with entries built from new_row.
  void replaceLiveIndexEntries(PrimaryKey pk, const Row& new_row,
                               TrxId trx_id);

  std::size_t removeAllIndexEntriesForPk(PrimaryKey pk);
  std::size_t removeMarkedIndexEntries(PrimaryKey pk, TrxId mark_trx);

 private:
  std::string name_;
  Schema schema_;
  std::vector<std::unique_ptr<SecondaryIndex>> indexes_;
  std::map<PrimaryKey, Version> heads_;
};

}  // namespace mvcc

#endif  // MVCC_TABLE_HPP
