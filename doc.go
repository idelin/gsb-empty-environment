// Package iceberg is a zero-dependency implementation of Apache Iceberg v2
// table metadata transactions and scan planning.
//
// The package keeps the three metadata layers explicit:
//
//	Metadata -> Snapshot.ManifestList -> ManifestFile.Entries -> DataFile
//
// Table handles commit through an in-memory compare-and-swap catalog. A
// stale handle is either rebased onto the latest generation (Append and
// other non-overlapping operations) or rejected with ErrValidationConflict.
//
// Two delete visibility rules are enforced everywhere:
//
//	POSITION_DELETE applies when data.sequence_number <= delete.sequence_number
//	EQUALITY_DELETE applies when data.sequence_number <  delete.sequence_number
//
// The strict inequality for equality deletes is what protects an upsert from
// deleting the new row written in the same transaction.
//
// Records are keyed by stable field ID, not by column name. Schemas and
// partition specs are versioned and retained, so renames, added/dropped
// columns, and partition evolution never require rewriting historical files.
package iceberg
