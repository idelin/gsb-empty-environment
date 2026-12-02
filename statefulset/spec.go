package statefulset

import "fmt"

// DefaultVolumeName is the conventional volumeClaimTemplate name.
const DefaultVolumeName = "data"

// DefaultStuckAfterTicks is the number of control-loop ticks a desired
// revision pod may remain not-Ready before the rollout is flagged stuck.
const DefaultStuckAfterTicks int64 = 5

// UnboundedConcurrency is the effective maxUnavailable value used by the
// Parallel policy when no explicit cap is configured.
const UnboundedConcurrency = 1 << 30

// PodName returns the stable StatefulSet pod name for the given ordinal:
// "<sts-name>-<ordinal>".
func PodName(stsName string, ordinal int) string {
	return fmt.Sprintf("%s-%d", stsName, ordinal)
}

// PVCName returns the stable PVC name for a replica ordinal:
// "<volume-name>-<sts-name>-<ordinal>".
func PVCName(volumeName, stsName string, ordinal int) string {
	if volumeName == "" {
		volumeName = DefaultVolumeName
	}
	return fmt.Sprintf("%s-%s-%d", volumeName, stsName, ordinal)
}

// Normalize validates spec and fills zero-value defaults. It is idempotent.
func Normalize(spec *Spec) error {
	if spec == nil {
		return fmt.Errorf("%w: nil spec", ErrInvalidSpec)
	}
	if spec.Name == "" {
		return fmt.Errorf("%w: Name is required", ErrInvalidSpec)
	}
	if spec.Replicas < 0 {
		return fmt.Errorf("%w: Replicas must be >= 0, got %d", ErrInvalidSpec, spec.Replicas)
	}

	if spec.Policy == "" {
		spec.Policy = OrderedReady
	}
	switch spec.Policy {
	case OrderedReady, Parallel:
	default:
		return fmt.Errorf("%w: unsupported PodManagementPolicy %q", ErrInvalidSpec, spec.Policy)
	}

	if spec.Update.Mode == "" {
		spec.Update.Mode = RollingUpdateMode
	}
	switch spec.Update.Mode {
	case RollingUpdateMode, OnDeleteMode:
	default:
		return fmt.Errorf("%w: unsupported update mode %q", ErrInvalidSpec, spec.Update.Mode)
	}

	ru := &spec.Update.RollingUpdate
	if ru.Partition != nil && *ru.Partition < 0 {
		return fmt.Errorf("%w: RollingUpdate.Partition must be >= 0, got %d", ErrInvalidSpec, *ru.Partition)
	}
	if ru.MaxUnavailable < 0 {
		return fmt.Errorf("%w: RollingUpdate.MaxUnavailable must be >= 0, got %d", ErrInvalidSpec, ru.MaxUnavailable)
	}

	if spec.Retention.WhenScaled == "" {
		spec.Retention.WhenScaled = RetainPVC
	}
	switch spec.Retention.WhenScaled {
	case RetainPVC, DeletePVC:
	default:
		return fmt.Errorf("%w: unsupported whenScaled retention %q", ErrInvalidSpec, spec.Retention.WhenScaled)
	}
	if spec.Retention.WhenDeleted == "" {
		spec.Retention.WhenDeleted = RetainPVC
	}
	switch spec.Retention.WhenDeleted {
	case RetainPVC, DeletePVC:
	default:
		return fmt.Errorf("%w: unsupported whenDeleted retention %q", ErrInvalidSpec, spec.Retention.WhenDeleted)
	}

	if spec.VolumeName == "" {
		spec.VolumeName = DefaultVolumeName
	}
	if spec.Template.Version == "" {
		if spec.Template.Image != "" {
			spec.Template.Version = spec.Template.Image
		} else {
			spec.Template.Version = "v1"
		}
	}
	if spec.StuckAfterTicks <= 0 {
		spec.StuckAfterTicks = DefaultStuckAfterTicks
	}
	return nil
}

// PartitionValue returns the configured canary boundary, treating nil as 0.
func (s Spec) PartitionValue() int {
	if s.Update.RollingUpdate.Partition == nil {
		return 0
	}
	return *s.Update.RollingUpdate.Partition
}

// EffectiveMaxUnavailable returns the concurrency cap used by the rollout
// scheduler. An explicit positive MaxUnavailable wins; otherwise OrderedReady
// is strictly serial (1) and Parallel is unbounded.
func (s Spec) EffectiveMaxUnavailable() int {
	if s.Update.RollingUpdate.MaxUnavailable > 0 {
		return s.Update.RollingUpdate.MaxUnavailable
	}
	if s.Policy == Parallel {
		return UnboundedConcurrency
	}
	return 1
}
