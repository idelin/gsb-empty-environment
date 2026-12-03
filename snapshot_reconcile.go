package snapshotcoord

import (
	"context"
	"errors"
	"fmt"
)

// ReconcileSnapshot runs one coordination state transition for a namespace-scoped Snapshot.
func (c *Coordinator) ReconcileSnapshot(ctx context.Context, namespace, name string) (*ReconcileResult, error) {
	if err := ctx.Err(); err != nil {
		return nil, err
	}
	if namespace == "" || name == "" {
		return nil, fmt.Errorf("%w: namespace and name are required", ErrInvalidRequest)
	}

	c.mu.Lock()
	defer c.mu.Unlock()
	return c.reconcileSnapshotLocked(ctx, namespace, name)
}

// DeleteSnapshot marks a Snapshot for deletion and runs the deletion state machine until it is
// blocked by clone references or a persistent CSI error. The internal CSI retry loop retries
// transient DeleteSnapshot failures until success or context cancellation.
func (c *Coordinator) DeleteSnapshot(ctx context.Context, namespace, name string) (*ReconcileResult, error) {
	if err := ctx.Err(); err != nil {
		return nil, err
	}
	if namespace == "" || name == "" {
		return nil, fmt.Errorf("%w: namespace and name are required", ErrInvalidRequest)
	}

	c.mu.Lock()
	defer c.mu.Unlock()

	snapshot, err := c.store.GetVolumeSnapshot(namespace, name)
	if err != nil {
		return nil, err
	}
	if snapshot.Meta.MarkDeletion(c.now()) {
		if err := c.store.PutVolumeSnapshot(snapshot); err != nil {
			return nil, err
		}
	}
	return c.reconcileSnapshotObjectLocked(ctx, snapshot)
}

func (c *Coordinator) reconcileSnapshotLocked(ctx context.Context, namespace, name string) (*ReconcileResult, error) {
	snapshot, err := c.store.GetVolumeSnapshot(namespace, name)
	if err != nil {
		if errors.Is(err, ErrNotFound) {
			return &ReconcileResult{
				Namespace:       namespace,
				SnapshotName:    name,
				Phase:           PhaseDeleted,
				SnapshotDeleted: true,
			}, nil
		}
		return nil, err
	}
	return c.reconcileSnapshotObjectLocked(ctx, snapshot)
}

func (c *Coordinator) reconcileSnapshotObjectLocked(ctx context.Context, snapshot *VolumeSnapshot) (*ReconcileResult, error) {
	if snapshot.Meta.DeletionTimestamp != nil {
		return c.reconcileSnapshotDeletionLocked(ctx, snapshot)
	}
	return c.reconcileActiveSnapshotLocked(ctx, snapshot)
}

func (c *Coordinator) reconcileActiveSnapshotLocked(ctx context.Context, snapshot *VolumeSnapshot) (*ReconcileResult, error) {
	result := newReconcileResult(snapshot)

	references, err := c.findClonePVCs(snapshot)
	if err != nil {
		return result, err
	}
	result.CloneReferences = len(references)
	snapshotChanged := false
	if len(references) > 0 {
		snapshotChanged = c.addSnapshotFinalizer(snapshot, FinalizerVolumeSnapshotAsSourceProtection) || snapshotChanged
	} else {
		snapshotChanged = c.removeSnapshotFinalizer(snapshot, FinalizerVolumeSnapshotAsSourceProtection) || snapshotChanged
	}

	switch {
	case snapshot.Status.BoundVolumeSnapshotContentName != "":
		contentName := snapshot.Status.BoundVolumeSnapshotContentName
		content, err := c.store.GetVolumeSnapshotContent(contentName)
		if err != nil {
			return result, fmt.Errorf("get bound VolumeSnapshotContent %q: %w", contentName, err)
		}
		if err := ValidateStaticBinding(snapshot, content); err != nil {
			return result, fmt.Errorf("invalid Snapshot/Content binding: %w", err)
		}

		snapshotChanged = c.addSnapshotFinalizer(snapshot, FinalizerVolumeSnapshotBoundProtection) || snapshotChanged
		contentChanged := c.addContentFinalizer(content, FinalizerVolumeSnapshotContentBoundProtection)
		if contentChanged {
			if err := c.store.PutVolumeSnapshotContent(content); err != nil {
				return result, err
			}
		}
		if c.syncReadyStatus(snapshot, content) {
			snapshotChanged = true
		}

		result.Bound = true
		result.ContentName = content.Meta.Name
		result.ReadyToUse = snapshot.Status.ReadyToUse
	case snapshot.Spec.Source.PersistentVolumeClaimName != "":
		changed, err := c.provisionDynamicContentLocked(ctx, snapshot)
		if err != nil {
			return result, err
		}
		snapshotChanged = snapshotChanged || changed
		result.Bound = true
		result.ContentName = snapshot.Status.BoundVolumeSnapshotContentName
		result.ReadyToUse = snapshot.Status.ReadyToUse
	default:
		result.Phase = PhasePending
	}

	if snapshotChanged {
		if err := c.store.PutVolumeSnapshot(snapshot); err != nil {
			return result, err
		}
	}

	if result.Phase == PhasePending {
		switch {
		case result.ReadyToUse:
			result.Phase = PhaseReady
		case result.Bound:
			result.Phase = PhaseBinding
		default:
			result.Phase = PhasePending
		}
	}
	return result, nil
}

// reconcileSnapshotDeletionLocked enforces the safe removal order:
//  1. Wait for and release volumesnapshot-as-source-protection after clone PVCs are gone.
//  2. Delete the bound Content and wait for volumesnapshotcontent-bound-protection removal,
//     including CSI DeleteSnapshot retry for Delete policy.
//  3. Remove volumesnapshot-bound-protection from the Snapshot and allow object termination.
func (c *Coordinator) reconcileSnapshotDeletionLocked(ctx context.Context, snapshot *VolumeSnapshot) (*ReconcileResult, error) {
	result := newReconcileResult(snapshot)
	result.Phase = PhaseDeleting

	references, err := c.findClonePVCs(snapshot)
	if err != nil {
		return result, err
	}
	result.CloneReferences = len(references)

	// Phase 1: clone source barrier. A live clone PVC keeps the Snapshot and its physical
	// snapshot dependency protected before Content/CSI deletion is started.
	if len(references) > 0 {
		c.addSnapshotFinalizer(snapshot, FinalizerVolumeSnapshotAsSourceProtection)
		if err := c.store.PutVolumeSnapshot(snapshot); err != nil {
			return result, err
		}
		result.Phase = PhaseWaitingForClone
		return result, nil
	}
	if c.removeSnapshotFinalizer(snapshot, FinalizerVolumeSnapshotAsSourceProtection) {
		if err := c.store.PutVolumeSnapshot(snapshot); err != nil {
			return result, err
		}
	}

	// Phase 2: drive the cluster-scoped Content deletion and its CSI cleanup.
	boundContentName := snapshot.Status.BoundVolumeSnapshotContentName
	if boundContentName != "" {
		content, err := c.store.GetVolumeSnapshotContent(boundContentName)
		switch {
		case err == nil:
			if content.Meta.MarkDeletion(c.now()) {
				if err := c.store.PutVolumeSnapshotContent(content); err != nil {
					return result, err
				}
			}
			deleted, err := c.reconcileContentDeletionLocked(ctx, content)
			if err != nil {
				result.ContentName = content.Meta.Name
				result.Phase = PhaseCSIRetry
				return result, err
			}
			result.ContentName = content.Meta.Name
			result.ContentDeleted = deleted
			if !deleted {
				result.Phase = PhaseWaitingForContent
				return result, nil
			}
		case errors.Is(err, ErrNotFound):
			// The binding dependency is already gone; proceed to release the Snapshot finalizer.
		default:
			return result, fmt.Errorf("get bound VolumeSnapshotContent %q: %w", boundContentName, err)
		}
	}

	// Phase 3: the Content and CSI snapshot dependency are resolved, so the Snapshot binding
	// protection can be removed last.
	c.removeSnapshotFinalizer(snapshot, FinalizerVolumeSnapshotBoundProtection)
	if len(snapshot.Meta.Finalizers) == 0 {
		if err := c.store.DeleteVolumeSnapshot(snapshot.Meta.Namespace, snapshot.Meta.Name); err != nil && !errors.Is(err, ErrNotFound) {
			return result, err
		}
		result.Phase = PhaseDeleted
		result.SnapshotDeleted = true
		return result, nil
	}
	if err := c.store.PutVolumeSnapshot(snapshot); err != nil {
		return result, err
	}
	result.Phase = PhaseDeleting
	return result, nil
}
