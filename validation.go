package snapshotcoord

// ValidateStaticContentReference checks only the Content -> VolumeSnapshot reverse identity.
//
// This is the first security gate for preconfigured static bindings. A Content is cluster-scoped,
// so its VolumeSnapshotRef namespace, name, and UID must all identify the exact target Snapshot.
func ValidateStaticContentReference(snapshot *VolumeSnapshot, content *VolumeSnapshotContent) error {
	if snapshot == nil {
		return newBindingMismatch(nil, content, "VolumeSnapshot", "non-nil", "nil")
	}
	if content == nil {
		return newBindingMismatch(snapshot, nil, "VolumeSnapshotContent", "non-nil", "nil")
	}
	if snapshot.Meta.Namespace == "" {
		return newBindingMismatch(snapshot, content, "metadata.namespace", "non-empty", "")
	}
	if snapshot.Meta.Name == "" {
		return newBindingMismatch(snapshot, content, "metadata.name", "non-empty", "")
	}
	if snapshot.Meta.UID == "" {
		return newBindingMismatch(snapshot, content, "metadata.uid", "non-empty", "")
	}
	if content.Meta.Name == "" {
		return newBindingMismatch(snapshot, content, "metadata.name", "non-empty", "")
	}

	ref := content.Spec.VolumeSnapshotRef
	if ref.Namespace != snapshot.Meta.Namespace {
		return newBindingMismatch(snapshot, content, "spec.volumeSnapshotRef.namespace", snapshot.Meta.Namespace, ref.Namespace)
	}
	if ref.Name != snapshot.Meta.Name {
		return newBindingMismatch(snapshot, content, "spec.volumeSnapshotRef.name", snapshot.Meta.Name, ref.Name)
	}
	if ref.UID != snapshot.Meta.UID {
		return newBindingMismatch(snapshot, content, "spec.volumeSnapshotRef.uid", snapshot.Meta.UID, ref.UID)
	}
	return nil
}

// ValidateStaticBinding checks both directions of a static binding:
// Snapshot.Status.BoundVolumeSnapshotContentName -> Content.Name and
// Content.Spec.VolumeSnapshotRef -> Snapshot namespace/name/UID.
//
// A non-empty Snapshot.Spec.Source.VolumeSnapshotContentName, when present, must also agree.
func ValidateStaticBinding(snapshot *VolumeSnapshot, content *VolumeSnapshotContent) error {
	if err := ValidateStaticContentReference(snapshot, content); err != nil {
		return err
	}
	if snapshot.Status.BoundVolumeSnapshotContentName != content.Meta.Name {
		return newBindingMismatch(
			snapshot,
			content,
			"status.boundVolumeSnapshotContentName",
			content.Meta.Name,
			snapshot.Status.BoundVolumeSnapshotContentName,
		)
	}
	if sourceContentName := snapshot.Spec.Source.VolumeSnapshotContentName; sourceContentName != "" && sourceContentName != content.Meta.Name {
		return newBindingMismatch(
			snapshot,
			content,
			"spec.source.volumeSnapshotContentName",
			content.Meta.Name,
			sourceContentName,
		)
	}
	return nil
}
