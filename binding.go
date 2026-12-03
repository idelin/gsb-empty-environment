package snapshotcoord

import (
	"context"
	"fmt"
)

// BindStatic validates and establishes a preconfigured static Snapshot/Content binding.
//
// The Content's reverse reference must exactly match the Snapshot namespace, name, and UID.
// Only after that gate passes does the controller set Status.BoundVolumeSnapshotContentName
// and mount the two binding finalizers. A failed cross-namespace attempt returns
// ErrStaticBindingMismatch and leaves both objects unmodified.
func (c *Coordinator) BindStatic(ctx context.Context, namespace, snapshotName, contentName string) (*VolumeSnapshot, error) {
	if err := ctx.Err(); err != nil {
		return nil, err
	}
	if namespace == "" || snapshotName == "" || contentName == "" {
		return nil, ErrInvalidRequest
	}

	c.mu.Lock()
	defer c.mu.Unlock()

	snapshot, err := c.store.GetVolumeSnapshot(namespace, snapshotName)
	if err != nil {
		return nil, err
	}
	content, err := c.store.GetVolumeSnapshotContent(contentName)
	if err != nil {
		return nil, err
	}
	if snapshot.Meta.DeletionTimestamp != nil {
		return nil, fmt.Errorf("%w: VolumeSnapshot %s/%s is marked for deletion", ErrInvalidRequest, namespace, snapshotName)
	}
	if content.Meta.DeletionTimestamp != nil {
		return nil, fmt.Errorf("%w: VolumeSnapshotContent %s is marked for deletion", ErrInvalidRequest, contentName)
	}

	if err := ValidateStaticContentReference(snapshot, content); err != nil {
		return nil, err
	}
	if sourceContentName := snapshot.Spec.Source.VolumeSnapshotContentName; sourceContentName != "" && sourceContentName != content.Meta.Name {
		return nil, newBindingMismatch(snapshot, content, "spec.source.volumeSnapshotContentName", content.Meta.Name, sourceContentName)
	}
	if existingBinding := snapshot.Status.BoundVolumeSnapshotContentName; existingBinding != "" && existingBinding != content.Meta.Name {
		return nil, fmt.Errorf(
			"%w: VolumeSnapshot %s/%s is already bound to %q and cannot be rebound to %q",
			ErrStaticBindingMismatch,
			namespace,
			snapshotName,
			existingBinding,
			content.Meta.Name,
		)
	}

	snapshot.Status.BoundVolumeSnapshotContentName = content.Meta.Name
	c.syncReadyStatus(snapshot, content)
	c.addSnapshotFinalizer(snapshot, FinalizerVolumeSnapshotBoundProtection)
	c.addContentFinalizer(content, FinalizerVolumeSnapshotContentBoundProtection)

	if err := c.store.PutVolumeSnapshot(snapshot); err != nil {
		return nil, err
	}
	if err := c.store.PutVolumeSnapshotContent(content); err != nil {
		return nil, err
	}

	if err := ValidateStaticBinding(snapshot, content); err != nil {
		return nil, err
	}
	return snapshot, nil
}

// syncReadyStatus copies Content readiness and accounting into the Snapshot status.
// It reports whether Snapshot status changed.
func (c *Coordinator) syncReadyStatus(snapshot *VolumeSnapshot, content *VolumeSnapshotContent) bool {
	changed := false
	if snapshot.Status.ReadyToUse != content.Status.ReadyToUse {
		snapshot.Status.ReadyToUse = content.Status.ReadyToUse
		changed = true
	}
	if snapshot.Status.RestoreSizeBytes != content.Status.RestoreSizeBytes {
		snapshot.Status.RestoreSizeBytes = content.Status.RestoreSizeBytes
		changed = true
	}
	if snapshot.Status.Message != content.Status.Message {
		snapshot.Status.Message = content.Status.Message
		changed = true
	}
	if content.Status.CreationTime != nil {
		if snapshot.Status.CreationTime == nil || !snapshot.Status.CreationTime.Equal(*content.Status.CreationTime) {
			creationTime := *content.Status.CreationTime
			snapshot.Status.CreationTime = &creationTime
			changed = true
		}
	}
	return changed
}
