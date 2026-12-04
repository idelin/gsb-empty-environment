// Package snapshotter implements an embeddable, metadata-only Snapshotter
// state machine and lease-aware garbage collector.
//
// The model follows the three snapshot kinds used by container runtimes:
// Active writable snapshots, immutable Committed layers, and read-only View
// snapshots. Parent relationships form a forest of committed layers. Mount
// parameter generation targets OverlayFS but does not perform any mounts.
//
// All mutation methods are safe for concurrent use. Garbage collection is
// performed under the same lock as state changes, so a concurrent Commit or
// Prepare can never observe a half-removed tree.
package snapshotter
