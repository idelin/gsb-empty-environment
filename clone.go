package snapshotcoord

import (
	"context"
	"errors"
	"fmt"
)

// CreateClonePVC atomically validates ReadyToUse, creates the clone PVC reference, and mounts
// volumesnapshot-as-source-protection on the source Snapshot.
//
// The coordinator mutex makes the readiness check, PVC insertion, and finalizer update a single
// critical section. A concurrent deletion reconciliation therefore either observes this PVC and
// keeps the source protection finalizer, or runs after the clone attempt and finds no reference.
func (c *Coordinator) CreateClonePVC(ctx context.Context, request ClonePVCRequest) (*PersistentVolumeClaim, error) {
	if err := ctx.Err(); err != nil {
		return nil, err
	}
	if request.Namespace == "" || request.Name == "" || request.SnapshotName == "" {
		return nil, fmt.Errorf("%w: namespace, PVC name, and snapshot name are required", ErrInvalidRequest)
	}

	c.mu.Lock()
	defer c.mu.Unlock()

	snapshot, err := c.store.GetVolumeSnapshot(request.Namespace, request.SnapshotName)
	if err != nil {
		return nil, err
	}
	if !snapshot.Status.ReadyToUse {
		return nil, fmt.Errorf("%w: %s/%s", ErrSnapshotNotReady, request.Namespace, request.SnapshotName)
	}

	if _, err := c.store.GetPersistentVolumeClaim(request.Namespace, request.Name); err == nil {
		return nil, fmt.Errorf("%w: PersistentVolumeClaim %s/%s", ErrAlreadyExists, request.Namespace, request.Name)
	} else if !IsNotFound(err) {
		return nil, err
	}

	pvc := &PersistentVolumeClaim{
		Meta: ObjectMeta{
			Namespace: request.Namespace,
			Name:      request.Name,
			UID:       request.UID,
		},
		Spec: PersistentVolumeClaimSpec{
			DataSource: &PVCDataSource{
				Kind: KindVolumeSnapshot,
				Name: request.SnapshotName,
			},
		},
	}
	if pvc.Meta.UID == "" {
		pvc.Meta.UID = newUID("pvc")
	}

	if err := c.store.PutPersistentVolumeClaim(pvc); err != nil {
		return nil, err
	}
	c.addSnapshotFinalizer(snapshot, FinalizerVolumeSnapshotAsSourceProtection)
	if err := c.store.PutVolumeSnapshot(snapshot); err != nil {
		return nil, err
	}
	return pvc, nil
}

// DeletePVC removes a clone PVC and immediately reconciles its VolumeSnapshot so the
// as-source finalizer can be removed once no clone references remain.
func (c *Coordinator) DeletePVC(ctx context.Context, namespace, name string) (*ReconcileResult, error) {
	if err := ctx.Err(); err != nil {
		return nil, err
	}
	if namespace == "" || name == "" {
		return nil, fmt.Errorf("%w: namespace and PVC name are required", ErrInvalidRequest)
	}

	c.mu.Lock()
	defer c.mu.Unlock()

	pvc, err := c.store.GetPersistentVolumeClaim(namespace, name)
	if err != nil {
		return nil, err
	}
	snapshotName := ""
	if pvc.Spec.DataSource != nil && (pvc.Spec.DataSource.Kind == "" || pvc.Spec.DataSource.Kind == KindVolumeSnapshot) {
		snapshotName = pvc.Spec.DataSource.Name
	}

	if err := c.store.DeletePersistentVolumeClaim(namespace, name); err != nil && !IsNotFound(err) {
		return nil, err
	}
	if snapshotName == "" {
		return &ReconcileResult{Namespace: namespace, Phase: PhaseBound}, nil
	}
	return c.reconcileSnapshotLocked(ctx, namespace, snapshotName)
}

// IsNotFound reports whether err wraps ErrNotFound.
func IsNotFound(err error) bool {
	return errors.Is(err, ErrNotFound)
}
