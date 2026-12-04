// Minimal embeddable walkthrough of the MVCC undo-chain + Purge library.
// Build via CMake target mvcc_demo, or compile examples/demo.cpp together
// with src/mvcc_engine.cpp using the strict C++17 warning flags.

#include "mvcc/engine.hpp"

#include <cstdint>
#include <iostream>
#include <string>

using namespace mvcc;

namespace {

Row orderRow(const std::string& customer, std::int64_t amount) {
  return Row{stringField(customer), intField(amount)};
}

void printRow(const std::string& label, const std::optional<Row>& row) {
  if (!row.has_value()) {
    std::cout << label << ": <absent>\n";
    return;
  }
  std::cout << label << ": customer=" << (*row)[0].asString()
            << " amount=" << (*row)[1].asInt() << '\n';
}

}  // namespace

int main() {
  EngineConfig config;
  config.records_per_page = 4;
  Engine engine(config);

  Schema schema;
  schema.columns.push_back(ColumnDef{"customer", ValueType::String});
  schema.columns.push_back(ColumnDef{"amount", ValueType::Int64});
  engine.createTable("orders", schema,
                     {IndexSpec{"idx_customer", 0}});

  // 1) Insert + commit: the Insert undo is released immediately; the version
  //    is born at the chain end sentinel.
  {
    auto tx = engine.begin();
    if (!tx->insert("orders", 1, orderRow("alice", 100))) {
      std::cerr << "insert failed: " << tx->lastError() << '\n';
      return 1;
    }
    tx->commit();
  }

  // 2) A long-lived snapshot opened before the following mutations.
  ReadViewPtr old_view = engine.snapshot();

  {
    auto tx = engine.begin();
    tx->update("orders", 1, orderRow("alice", 200));
    tx->commit();
  }
  {
    auto tx = engine.begin();
    tx->update("orders", 1, orderRow("alice", 300));
    tx->commit();
  }
  {
    auto tx = engine.begin();
    tx->erase("orders", 1);  // delete-mark only
    tx->commit();
  }

  // 3) The old view walks roll_ptr hops through DeleteMark + Update undos and
  //    reconstructs the committed seed version (alice, 100).
  ResolveResult historical = engine.resolve("orders", 1, *old_view);
  std::cout << "old snapshot status=" << static_cast<int>(historical.status)
            << " hops=" << historical.hops << '\n';
  printRow("old snapshot sees", historical.row);

  auto latest_view = engine.snapshot();
  printRow("latest snapshot sees", engine.readPk("orders", 1, *latest_view));

  // 4) Purge cannot advance past the oldest live ReadView watermark.
  PurgeResult blocked = engine.purge();
  std::cout << "purge while old view open: nodes="
            << blocked.history_nodes_purged << '\n';

  // 5) Close the old view; Purge drains the History List in trx_no order and
  //    physically removes the delete-marked record + secondary index entry.
  old_view.reset();
  latest_view.reset();
  PurgeResult purged = engine.purge();
  std::cout << "purge after views closed: nodes="
            << purged.history_nodes_purged
            << " clustered_removed=" << purged.clustered_records_removed
            << " index_entries_removed=" << purged.secondary_entries_removed
            << " pages_recycled=" << purged.undo_pages_recycled << '\n';

  auto final_view = engine.snapshot();
  printRow("final snapshot sees", engine.readPk("orders", 1, *final_view));
  std::cout << "integrity ok=" << engine.integrityCheck().ok << '\n';
  return 0;
}
