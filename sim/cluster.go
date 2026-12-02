// Package sim provides a deterministic in-memory Kubernetes-like cluster that
// implements statefulset.Store together with logical-clock progression and
// replica fault injection. It is used by the simulation scenarios and tests
// to verify ordering invariants and PVC lifecycle without any external
// dependency.
package sim

import (
	"fmt"
	"sort"

	"prescreen.local/ps-187ff48e74/statefulset"
)

// FaultKind selects a fault injection mode.
type FaultKind string

const (
	// FaultNone disables faults.
	FaultNone FaultKind = ""
	// FaultBadRevision makes pods whose revision matches Fault.Version never
	// become Ready (simulates a bad image/version stuck rollout).
	FaultBadRevision FaultKind = "BadRevision"
	// FaultCrashLoop makes a ready pod crash and restart on a fixed cadence.
	FaultCrashLoop FaultKind = "CrashLoop"
)

// Fault is an injected replica fault. Ordinal selects the replica; for
// FaultBadRevision Version selects the affected template revision.
type Fault struct {
	Ordinal    int
	Kind       FaultKind
	Version    string
	CrashEvery int64
}

type simPod struct {
	view        statefulset.PodView
	born        int64
	terminateAt int64
	nextCrashAt int64
	recoverAt   int64
	crashes     int
}

// Cluster is the simulated control-plane world. It is a single-goroutine,
// deterministic store: each Advance advances the logical clock by one tick and
// progresses readiness/termination state.
type Cluster struct {
	now int64

	pods map[int]*simPod
	pvcs map[string]statefulset.PVCView

	faults map[int]Fault

	// ReadyDelay is the number of ticks after creation before a healthy pod
	// becomes Ready.
	ReadyDelay int64
	// TerminateDelay is the number of ticks after DeletePod before the pod
	// record is removed.
	TerminateDelay int64

	// Events records out-of-band and lifecycle occurrences for debugging.
	Events []string
}

// NewCluster creates a cluster with one-tick readiness/termination delays.
func NewCluster() *Cluster {
	return &Cluster{
		pods:           map[int]*simPod{},
		pvcs:           map[string]statefulset.PVCView{},
		faults:         map[int]Fault{},
		ReadyDelay:     1,
		TerminateDelay: 1,
	}
}

// Now returns the current logical tick.
func (c *Cluster) Now() int64 { return c.now }

// SetFault installs (or replaces) a fault for an ordinal.
func (c *Cluster) SetFault(fault Fault) {
	c.faults[fault.Ordinal] = fault
}

// ClearFault removes the fault for an ordinal.
func (c *Cluster) ClearFault(ordinal int) {
	delete(c.faults, ordinal)
}

// KillPod removes a pod out-of-band, simulating an unexpected replica/node
// failure. The controller observes the missing ordinal on its next pass and
// recreates it from the current desired template.
func (c *Cluster) KillPod(ordinal int) {
	if pod, ok := c.pods[ordinal]; ok {
		c.Events = append(c.Events, fmt.Sprintf("tick %d: injected kill of pod %s (crashes=%d)",
			c.now, pod.view.Name, pod.crashes))
		delete(c.pods, ordinal)
	}
}

// Advance moves the world one tick forward and progresses pod lifecycle.
func (c *Cluster) Advance() {
	c.now++
	for ordinal, pod := range c.pods {
		view := &pod.view
		if view.Deleting {
			if c.now >= pod.terminateAt {
				c.Events = append(c.Events, fmt.Sprintf("tick %d: pod %s terminated", c.now, view.Name))
				delete(c.pods, ordinal)
			}
			continue
		}

		if fault, ok := c.faults[ordinal]; ok {
			if fault.Kind == FaultBadRevision && fault.Version != "" && view.Revision == fault.Version {
				view.Ready = false
				view.Phase = statefulset.PodRunning
				continue
			}
			if fault.Kind == FaultCrashLoop {
				c.advanceCrashLoop(pod, fault)
				continue
			}
		}

		if !view.Ready && c.now-pod.born >= c.ReadyDelay {
			view.Ready = true
			view.Phase = statefulset.PodRunning
		}
	}
}

func (c *Cluster) advanceCrashLoop(pod *simPod, fault Fault) {
	view := &pod.view
	if !view.Ready {
		if pod.recoverAt > 0 && c.now >= pod.recoverAt {
			view.Ready = true
			view.Phase = statefulset.PodRunning
			pod.recoverAt = 0
			if fault.CrashEvery > 0 {
				pod.nextCrashAt = c.now + fault.CrashEvery
			}
			return
		}
		if pod.recoverAt == 0 && c.now-pod.born >= c.ReadyDelay {
			view.Ready = true
			view.Phase = statefulset.PodRunning
			if fault.CrashEvery > 0 {
				pod.nextCrashAt = c.now + fault.CrashEvery
			}
		}
		return
	}
	if fault.CrashEvery > 0 && pod.nextCrashAt > 0 && c.now >= pod.nextCrashAt {
		view.Ready = false
		pod.crashes++
		pod.recoverAt = c.now + c.ReadyDelay
		pod.nextCrashAt = 0
		c.Events = append(c.Events, fmt.Sprintf("tick %d: pod %s crash #%d", c.now, view.Name, pod.crashes))
	}
}

// SnapshotPods returns sorted copies of all observed pods.
func (c *Cluster) SnapshotPods() []statefulset.PodView {
	out := make([]statefulset.PodView, 0, len(c.pods))
	for _, pod := range c.pods {
		out = append(out, pod.view)
	}
	sort.Slice(out, func(i, j int) bool { return out[i].Ordinal < out[j].Ordinal })
	return out
}

// SnapshotPVCs returns sorted copies of all observed PVCs.
func (c *Cluster) SnapshotPVCs() []statefulset.PVCView {
	out := make([]statefulset.PVCView, 0, len(c.pvcs))
	for _, pvc := range c.pvcs {
		out = append(out, pvc)
	}
	sort.Slice(out, func(i, j int) bool { return out[i].Ordinal < out[j].Ordinal })
	return out
}

// Snapshot captures pods and PVCs at the current clock.
type Snapshot struct {
	Now  int64
	Pods []statefulset.PodView
	PVCs []statefulset.PVCView
}

// Snapshot returns the current world snapshot.
func (c *Cluster) Snapshot() Snapshot {
	return Snapshot{Now: c.now, Pods: c.SnapshotPods(), PVCs: c.SnapshotPVCs()}
}

// ListPods implements statefulset.Store.
func (c *Cluster) ListPods() ([]statefulset.PodView, error) {
	return c.SnapshotPods(), nil
}

// ListPVCs implements statefulset.Store.
func (c *Cluster) ListPVCs() ([]statefulset.PVCView, error) {
	return c.SnapshotPVCs(), nil
}

// CreatePod implements statefulset.Store.
func (c *Cluster) CreatePod(spec statefulset.PodSpec) error {
	if _, exists := c.pods[spec.Ordinal]; exists {
		return fmt.Errorf("sim cluster: pod ordinal %d already exists", spec.Ordinal)
	}
	c.pods[spec.Ordinal] = &simPod{
		view: statefulset.PodView{
			Ordinal:    spec.Ordinal,
			Name:       spec.Name,
			Revision:   spec.Template.Version,
			RevisionID: spec.RevisionID,
			Phase:      statefulset.PodPending,
			Ready:      false,
			PVCName:    spec.PVCName,
			BornTick:   c.now,
		},
		born: c.now,
	}
	return nil
}

// DeletePod implements statefulset.Store. Deletion is delayed by
// TerminateDelay ticks to model termination propagation.
func (c *Cluster) DeletePod(ordinal int) error {
	pod, ok := c.pods[ordinal]
	if !ok || pod.view.Deleting {
		return nil
	}
	pod.view.Deleting = true
	pod.view.Ready = false
	pod.view.Phase = statefulset.PodTerminating
	pod.terminateAt = c.now + c.TerminateDelay
	return nil
}

// CreatePVC implements statefulset.Store.
func (c *Cluster) CreatePVC(spec statefulset.PVCSpec) error {
	if _, exists := c.pvcs[spec.Name]; exists {
		return nil
	}
	c.pvcs[spec.Name] = statefulset.PVCView{
		Name:       spec.Name,
		Ordinal:    spec.Ordinal,
		VolumeName: spec.VolumeName,
		Bound:      true,
	}
	return nil
}

// DeletePVC implements statefulset.Store.
func (c *Cluster) DeletePVC(name string) error {
	delete(c.pvcs, name)
	return nil
}

// PVCOrdinals returns the sorted ordinals of currently existing PVCs.
func (c *Cluster) PVCOrdinals() []int {
	ordinals := make([]int, 0, len(c.pvcs))
	for _, pvc := range c.pvcs {
		ordinals = append(ordinals, pvc.Ordinal)
	}
	sort.Ints(ordinals)
	return ordinals
}

// PodOrdinals returns the sorted ordinals of currently existing pods.
func (c *Cluster) PodOrdinals() []int {
	ordinals := make([]int, 0, len(c.pods))
	for ordinal := range c.pods {
		ordinals = append(ordinals, ordinal)
	}
	sort.Ints(ordinals)
	return ordinals
}

// RevisionAt returns the revision version of the pod at ordinal.
func (c *Cluster) RevisionAt(ordinal int) (string, bool) {
	pod, ok := c.pods[ordinal]
	if !ok {
		return "", false
	}
	return pod.view.Revision, true
}

// ReadyAt reports whether the pod at ordinal exists and is Ready.
func (c *Cluster) ReadyAt(ordinal int) bool {
	pod, ok := c.pods[ordinal]
	return ok && pod.view.Ready && !pod.view.Deleting
}
