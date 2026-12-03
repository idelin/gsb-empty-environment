package snapshotcoord

import (
	"errors"
	"fmt"
)

var (
	// ErrNotFound indicates that a VolumeSnapshot, VolumeSnapshotContent, or PVC does not exist.
	ErrNotFound = errors.New("snapshotcoord: object not found")
	// ErrStaticBindingMismatch indicates that a static Content does not bidirectionally match the Snapshot.
	ErrStaticBindingMismatch = errors.New("snapshotcoord: static VolumeSnapshot binding reference mismatch")
	// ErrSnapshotNotReady prevents cloning from a snapshot that is not ReadyToUse.
	ErrSnapshotNotReady = errors.New("snapshotcoord: VolumeSnapshot is not ReadyToUse")
	// ErrAlreadyExists indicates that a cloned PVC or another object already exists.
	ErrAlreadyExists = errors.New("snapshotcoord: object already exists")
	// ErrInvalidRequest indicates missing or invalid coordinator input.
	ErrInvalidRequest = errors.New("snapshotcoord: invalid request")
	// ErrInvalidDeletionPolicy indicates an unsupported Content deletion policy.
	ErrInvalidDeletionPolicy = errors.New("snapshotcoord: invalid deletion policy")
	// ErrCSIHandleMissing indicates that a Delete policy Content has no CSI snapshot handle.
	ErrCSIHandleMissing = errors.New("snapshotcoord: CSI snapshot handle is missing")
	// ErrCSIDriverUnavailable indicates that dynamic creation or deletion has no driver.
	ErrCSIDriverUnavailable = errors.New("snapshotcoord: CSI driver is unavailable")
)

// BindingMismatchError identifies the exact reference field that failed the bidirectional check.
type BindingMismatchError struct {
	SnapshotNamespace string
	SnapshotName      string
	ContentName       string
	Field             string
	Expected          string
	Actual            string
}

func (e *BindingMismatchError) Error() string {
	return fmt.Sprintf(
		"%s: VolumeSnapshot %s/%s cannot bind VolumeSnapshotContent %s: %s mismatch (expected %q, got %q)",
		ErrStaticBindingMismatch,
		e.SnapshotNamespace,
		e.SnapshotName,
		e.ContentName,
		e.Field,
		e.Expected,
		e.Actual,
	)
}

// Unwrap makes errors.Is(err, ErrStaticBindingMismatch) work for detailed validation failures.
func (e *BindingMismatchError) Unwrap() error {
	return ErrStaticBindingMismatch
}

func newBindingMismatch(
	snapshot *VolumeSnapshot,
	content *VolumeSnapshotContent,
	field string,
	expected string,
	actual string,
) *BindingMismatchError {
	snapshotNamespace := ""
	snapshotName := ""
	contentName := ""
	if snapshot != nil {
		snapshotNamespace = snapshot.Meta.Namespace
		snapshotName = snapshot.Meta.Name
	}
	if content != nil {
		contentName = content.Meta.Name
	}
	return &BindingMismatchError{
		SnapshotNamespace: snapshotNamespace,
		SnapshotName:      snapshotName,
		ContentName:       contentName,
		Field:             field,
		Expected:          expected,
		Actual:            actual,
	}
}
