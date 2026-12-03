package snapshotcoord

import (
	"context"
	"errors"
	"fmt"
)

// ReconcileContent runs Content finalizer and deletion-policy reconciliation.
func (c *Coordinator) ReconcileContent(ctx context.Context, name string) (*ReconcileResult, error) {
	if err := ctx.Err(); err != nil {
		return nil, err
	}
	if name == "" {
		return nil, fmt.Errorf("%w: Content name is required", ErrInvalidRequest)
	}

	c.mu.Lock()
	defer c.mu.Unlock()

	content, err := c.store.GetVolumeSnapshotContent(name)
	if err != nil {
		return nil, err
	}
	result := &ReconcileResult{ContentName: name}

	if content.Meta.DeletionTimestamp != nil {
		deleted, err := c.reconcileContentDeletionLocked(ctx, content)
		result.ContentDeleted = deleted
		if err != nil {
			result.Phase = PhaseCSIRetry
			return result, err
		}
		if deleted {
			result.Phase = PhaseDeleted
		} else {
			result.Phase = PhaseDeleting
		}
		return result, nil
	}

	if c.addContentFinalizer(content, FinalizerVolumeSnapshotContentBoundProtection) {
		if err := c.store.PutVolumeSnapshotContent(content); err != nil {
			return result, err
		}
	}
	result.Phase = PhaseBound
	return result, nil
}

// reconcileContentDeletionLocked performs the Content-specific safe release:
// Delete invokes CSI DeleteSnapshot with retries and only removes the Content finalizer after
// success; Retain skips CSI deletion and releases the Content while preserving the snapshot.
func (c *Coordinator) reconcileContentDeletionLocked(ctx context.Context, content *VolumeSnapshotContent) (bool, error) {
	if c.addContentFinalizer(content, FinalizerVolumeSnapshotContentBoundProtection) {
		if err := c.store.PutVolumeSnapshotContent(content); err != nil {
			return false, err
		}
	}

	policy := content.Spec.DeletionPolicy
	if policy == "" {
		policy = c.defaultPolicy
	}

	switch policy {
	case DeletionPolicyDelete:
		handle := content.CSISnapshotHandle()
		if handle == "" {
			content.Status.Message = fmt.Sprintf("%v: content %s", ErrCSIHandleMissing, content.Meta.Name)
			_ = c.store.PutVolumeSnapshotContent(content)
			return false, fmt.Errorf("%w: VolumeSnapshotContent %s", ErrCSIHandleMissing, content.Meta.Name)
		}
		if err := c.deleteCSISnapshotWithRetry(ctx, handle); err != nil {
			content.Status.Message = err.Error()
			_ = c.store.PutVolumeSnapshotContent(content)
			return false, err
		}
	case DeletionPolicyRetain:
		// Retain is intentional: the physical CSI snapshot must remain after the Content object
		// and its bound-protection finalizer are released.
	default:
		return false, fmt.Errorf("%w: Content %s policy %q", ErrInvalidDeletionPolicy, content.Meta.Name, policy)
	}

	c.removeContentFinalizer(content, FinalizerVolumeSnapshotContentBoundProtection)
	if err := c.store.PutVolumeSnapshotContent(content); err != nil {
		return false, err
	}
	if err := c.store.DeleteVolumeSnapshotContent(content.Meta.Name); err != nil && !errors.Is(err, ErrNotFound) {
		return false, err
	}
	return true, nil
}
