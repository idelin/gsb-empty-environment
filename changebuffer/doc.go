// Package changebuffer implements an InnoDB-style lazy Change Buffer
// (insert/change buffer) for a high-throughput OLTP secondary index.
//
// The package is standard-library only and is importable as
//
//	import "prescreen.local/ps-b24b8745c3/changebuffer"
//
// # Model
//
// A non-unique secondary index is a B+ tree of fixed-size pages. Mutations
// are Insert, Delete-Mark (the record stays on the page with a delete flag)
// and Delete-Purge (the delete-marked record is physically removed).
//
// When a mutation targets a cold leaf page that is not resident in the
// buffer pool, the engine does not perform a random disk read. Instead the
// increment is appended to the Change Buffer and organized in an AVL ordered
// tree keyed by the strict commit tuple (SpaceID, PageID, SeqNo).
//
// Before any reader or writer is allowed to touch a leaf page that is being
// swapped in, all pending increments for that page are extracted in SeqNo
// order and atomically fused (Apply & Truncate) onto the physical page through
// the same B+ tree code path used by the fully synchronous reference tree.
//
// Admission is decided by a Filter backed by the IBUF_BITMAP page-level free
// space bitmap with four water levels (Critical/Low/Medium/High). Unique
// indexes and space-critical pages are always rejected from buffering and
// degrade to a synchronous physical-page read (which first merges any
// outstanding batch for the page). A background cleaner performs low-watermark
// scan-and-merge cleanup.
//
// The package ships a randomized differential harness against Reference (a
// fully synchronous unbuffered B+ tree) and water-level overflow boundary
// tests; run `go test ./...`.
package changebuffer
