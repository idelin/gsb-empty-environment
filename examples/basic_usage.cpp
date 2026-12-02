#include "mvcc/mvcc.hpp"

#include <iostream>
#include <string>

using namespace mvcc;

int main() {
  MVCCEngine engine;

  Transaction tx = engine.begin();
  const std::uint64_t account_row =
      engine.insert(tx, {"alice", "balance=100"});

  engine.savepoint(tx, "audit-sp");
  engine.insert(tx, {"temporary-audit-row"});
  engine.rollback_to_savepoint(tx, "audit-sp");

  const WriteResult updated =
      engine.update(tx, account_row, {"alice", "balance=120"}, true);
  if (updated.status != WriteStatus::Ok) {
    std::cerr << "update failed\n";
    return 1;
  }
  engine.commit(tx);

  const Snapshot snapshot = engine.snapshot();
  for (const Row& row : engine.scan(snapshot)) {
    std::cout << "row=" << row.row_id << " value=";
    for (std::size_t i = 0; i < row.values.size(); ++i) {
      if (i != 0) {
        std::cout << '|';
      }
      std::cout << row.values[i];
    }
    std::cout << '\n';
  }

  const VacuumStats vacuum = engine.vacuum();
  std::cout << "vacuum removed=" << vacuum.removed_versions
            << " frozen=" << vacuum.frozen_xmin
            << " relfrozenxid=" << vacuum.new_relfrozenxid << '\n';

  XidAllocator boundary(MaxXid, MaxXid - std::uint32_t{10});
  std::cout << "boundary sequence=" << boundary.allocate() << ','
            << boundary.allocate() << '\n';

  return 0;
}
