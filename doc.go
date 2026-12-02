// Package mirror implements an in-memory, standard-library-only model of
// asynchronous block-device mirroring and split-brain arbitration.
//
// The package follows the important structural ideas of RBD-style mirroring:
//
//   - A replica has a primary or secondary role.
//   - Writes are appended to a journal as ordered, striped journal entries.
//   - Every journal entry belongs to a tag. Tags form a monotonic ancestor
//     chain and record both predecessor_tag_tid and predecessor_entry_tid.
//   - A secondary replays entries incrementally and keeps client commit
//     positions as resumable cursors.
//   - A planned failover closes the active tag, catches the secondary up to
//     that tag's predecessor entry boundary, and only then opens a new tag.
//   - A forced promotion creates a second branch. On reconnect, lineage is
//     compared before any entry or block is replayed. A fork permanently
//     blocks replay with StateSplitBrain until an operator selects a winner.
//   - Healing rolls the losing site back to the exact fork boundary and
//     copies only differing block extents from the selected winner.
//
// All state is guarded by sync.RWMutex. The implementation is intended for a
// control-plane simulator and for embedding in tests; it does not perform
// network I/O itself.
package mirror
