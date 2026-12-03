package snapshotcoord

import (
	"context"
	"errors"
	"fmt"
)

// provisionDynamicContentLocked creates a CSI snapshot and its cluster-scoped Content for a
// Snapshot sourced from a PVC. The Content reverse reference is always constructed from the
// exact Snapshot identity and validated before binding finalizers are mounted.
func (c *Coordinator) provisionDynamicContentLocked(ctx context.Context, snapshot *VolumeSnapshot) (bool, error) {
	if c.creator == nil {
		return false, fmt.Errorf("%w: dynamic VolumeSnapshot %s/%s requires a CSI creator", ErrCSIDriverUnavailable, snapshot.Meta.Namespace, snapshot.Meta.Name)
	}
	sourcePVC, err := c.store.GetPersistentVolumeClaim(snapshot.Meta.Namespace, snapshot.Spec.Source.PersistentVolumeClaimName)
	if err != nil {
		return false, fmt.Errorf("source PVC %s/%s: %w", snapshot.Meta.Namespace, snapshot.Spec.Source.PersistentVolumeClaimName, err)
	}

	changed := false
	if snapshot.Meta.UID == "" {
		snapshot.Meta.UID = newUID("vs")
		changed = true
	}
	contentName := "snapcontent-" + snapshot.Meta.UID
	content, err := c.store.GetVolumeSnapshotContent(contentName)
	if errors.Is(err, ErrNotFound) {
		result, createErr := c.creator.CreateSnapshot(ctx, CreateSnapshotRequest{
			Driver:             c.driverName,
			Namespace:          snapshot.Meta.Namespace,
			VolumeSnapshotName: snapshot.Meta.Name,
			SourcePVCName:      sourcePVC.Meta.Name,
		})
		if createErr != nil {
			return changed, fmt.Errorf("CSI CreateSnapshot for %s/%s: %w", snapshot.Meta.Namespace, snapshot.Meta.Name, createErr)
		}

		creationTime := result.CreationTime
		if creationTime.IsZero() {
			creationTime = c.now()
		}
		content = &VolumeSnapshotContent{
			Meta: ObjectMeta{
				Name: contentName,
				UID:  newUID("vsc"),
			},
			Spec: VolumeSnapshotContentSpec{
				Driver:         c.driverName,
				DeletionPolicy: c.defaultPolicy,
				VolumeSnapshotRef: VolumeSnapshotRef{
					Namespace: snapshot.Meta.Namespace,
					Name:      snapshot.Meta.Name,
					UID:       snapshot.Meta.UID,
				},
				SourceHandle: result.SnapshotHandle,
			},
			Status: VolumeSnapshotContentStatus{
				SnapshotHandle:   result.SnapshotHandle,
				ReadyToUse:       result.ReadyToUse,
				CreationTime:     &creationTime,
				RestoreSizeBytes: result.RestoreSizeBytes,
			},
		}
		c.addContentFinalizer(content, FinalizerVolumeSnapshotContentBoundProtection)
		if err := c.store.PutVolumeSnapshotContent(content); err != nil {
			return changed, err
		}
	} else if err != nil {
		return changed, err
	}

	if err := ValidateStaticContentReference(snapshot, content); err != nil {
		return changed, fmt.Errorf("dynamic content reverse reference invalid: %w", err)
	}
	if c.addContentFinalizer(content, FinalizerVolumeSnapshotContentBoundProtection) {
		if err := c.store.PutVolumeSnapshotContent(content); err != nil {
			return changed, err
		}
	}

	snapshot.Status.BoundVolumeSnapshotContentName = content.Meta.Name
	if c.syncReadyStatus(snapshot, content) {
		changed = true
	}
	if c.addSnapshotFinalizer(snapshot, FinalizerVolumeSnapshotBoundProtection) {
		changed = true
	}
	return changed, nil
}
