// Package snapshotcoord implements a stdlib-only coordination state machine for the
// namespace-scoped VolumeSnapshot and cluster-scoped VolumeSnapshotContent lifecycle.
//
// The package enforces three safety boundaries:
//
//   - Static bindings are accepted only after the Snapshot.Status.BoundVolumeSnapshotContentName
//     and Content.Spec.VolumeSnapshotRef namespace/name/UID references match bidirectionally.
//   - Clone PVC creation requires VolumeSnapshot.Status.ReadyToUse and mounts
//     volumesnapshot-as-source-protection atomically with the PVC reference.
//   - Deletion follows clone-reference protection, Content deletion policy, CSI
//     DeleteSnapshot retry, and then the ordered removal of the three finalizers.
//
// The Coordinator uses a Store abstraction for Kubernetes or in-memory persistence and a
// SnapshotDeleter/SnapshotCreator CSI boundary. MemoryStore and the test suite provide a
// runnable reference implementation and security regression coverage.
package snapshotcoord
