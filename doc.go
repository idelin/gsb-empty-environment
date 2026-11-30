// Package broker implements the partition storage and transaction-coordination
// primitives needed for idempotent producers and exactly-once transactions.
//
// The package has four layers:
//
//   - ProducerStateManager validates 31-bit producer sequences, wraps
//     INT32_MAX to zero, retains five recent batches per ProducerID, and
//     returns original offsets for idempotent retries.
//   - TransactionCoordinator drives Empty -> Ongoing -> Prepare* -> Complete*,
//     fences old producer epochs, and aborts unfinished work on reinitialization.
//   - Partition assigns offsets, maintains the pending transaction table, LSO,
//     aborted-transaction index, and read_committed/read_uncommitted reads.
//   - Broker connects producer, partition, and coordinator state for end-to-end
//     transactional appends and control markers.
//
// The package has no dependencies outside the Go standard library.
package broker
