package statefulset

import (
	"fmt"
	"sort"
)

// Reconciler is the StatefulSet reconcile state machine. One instance is the
// controller's long-lived loop state; call Reconcile once per control-loop
// tick. All decision logic is deterministic and depends only on Spec plus
// the observed Store state.
type Reconciler struct {
	spec  Spec
	store Store

	revisions []Revision
	desiredID int

	deleting        bool
	retainEventSent bool

	tick   int64
	seq    int
	trace  []ActionRecord
	events []Event

	// updateMarkers tracks ordinals whose rebuild has been started (a delete
	// was issued for the rolling/rollback wave) and that have not yet been
	// observed Ready on the desired revision. It drives the maxUnavailable
	// concurrency window and the OrderedReady serial gate.
	updateMarkers map[int]int64
	// unreadySince records the first tick at which a desired-revision pod
	// was observed not Ready, for stuck/bad-revision detection.
	unreadySince map[int]int64

	stuck            bool
	stuckReason      string
	rollbackActive   bool
	rollbackTargetID int

	status Status
}

// NewReconciler creates a reconciler for spec against store and records the
// initial template as revision 1.
func NewReconciler(spec Spec, store Store) (*Reconciler, error) {
	if store == nil {
		return nil, fmt.Errorf("%w: nil store", ErrInvalidSpec)
	}
	if err := Normalize(&spec); err != nil {
		return nil, err
	}
	r := &Reconciler{
		spec:          spec,
		store:         store,
		desiredID:     1,
		updateMarkers: map[int]int64{},
		unreadySince:  map[int]int64{},
	}
	r.revisions = []Revision{{
		ID:          1,
		Version:     spec.Template.Version,
		Image:       spec.Template.Image,
		CreatedTick: 0,
		Cause:       "initial",
	}}
	r.status = Status{
		Replicas:             spec.Replicas,
		Policy:               spec.Policy,
		UpdateMode:           spec.Update.Mode,
		Partition:            spec.PartitionValue(),
		ConfiguredMaxUnavail: spec.Update.RollingUpdate.MaxUnavailable,
		EffectiveMaxUnavail:  spec.EffectiveMaxUnavailable(),
		DesiredVersion:       spec.Template.Version,
	}
	return r, nil
}

// Spec returns a copy of the current desired spec.
func (r *Reconciler) Spec() Spec { return r.spec }

// Status returns the latest computed status (zero value before first Reconcile).
func (r *Reconciler) Status() Status { return r.status }

// Tick returns the number of Reconcile passes executed.
func (r *Reconciler) Tick() int64 { return r.tick }

// Trace returns a copy of the full ordered action audit log.
func (r *Reconciler) Trace() []ActionRecord {
	out := make([]ActionRecord, len(r.trace))
	copy(out, r.trace)
	return out
}

// Events returns a copy of the lifecycle event log.
func (r *Reconciler) Events() []Event {
	out := make([]Event, len(r.events))
	copy(out, r.events)
	return out
}

// Revisions returns a copy of the rollout revision history.
func (r *Reconciler) Revisions() []Revision {
	out := make([]Revision, len(r.revisions))
	copy(out, r.revisions)
	return out
}

// UpdateSpec mutates the desired spec through mutate and re-normalizes it. A
// change to Template.Version appends a new revision and resets in-flight
// rollout tracking; replica count, policy, partition and retention changes do
// not create revisions.
func (r *Reconciler) UpdateSpec(mutate func(*Spec)) error {
	if mutate == nil {
		return fmt.Errorf("%w: nil mutate function", ErrInvalidSpec)
	}
	oldVersion := r.spec.Template.Version
	mutate(&r.spec)
	if err := Normalize(&r.spec); err != nil {
		return err
	}
	if r.spec.Template.Version != oldVersion {
		rev := r.appendRevision(r.spec.Template, "update")
		r.resetRolloutTracking()
		r.rollbackActive = false
		r.rollbackTargetID = 0
		r.addEvent(EventRevisionUpdated, fmt.Sprintf(
			"template version %q -> %q; revision %d is now desired",
			oldVersion, r.spec.Template.Version, rev.ID))
	}
	return nil
}

// SetPartition moves the RollingUpdate Partition canary boundary.
func (r *Reconciler) SetPartition(partition int) {
	p := partition
	r.spec.Update.RollingUpdate.Partition = &p
}

// DeleteStatefulSet requests full deletion of the StatefulSet: all replicas
// are drained according to policy and PVCs are handled by WhenDeleted.
func (r *Reconciler) DeleteStatefulSet() {
	if r.deleting {
		return
	}
	r.deleting = true
	r.addEvent(EventDeleting, "StatefulSet deletion requested; draining replicas")
}

// Deleting reports whether StatefulSet deletion has been requested.
func (r *Reconciler) Deleting() bool { return r.deleting }

// RollbackPrevious safely rolls back to the revision immediately preceding
// the current desired revision. When force is false the rollback is refused
// unless the current rollout has been observed stuck/unhealthy, matching the
// "bad version stuck" recovery path. A rollback appends a new revision that
// carries the old template (as kubectl rollout undo does) and drives the same
// ordered rebuild machinery back to the known-good version.
func (r *Reconciler) RollbackPrevious(force bool) (Revision, error) {
	if r.desiredID < 2 {
		return Revision{}, ErrNoPreviousRevision
	}
	return r.RollbackToRevision(r.desiredID-1, force)
}

// RollbackToRevision rolls back to an explicit historical revision ID.
func (r *Reconciler) RollbackToRevision(id int, force bool) (Revision, error) {
	var target *Revision
	for i := range r.revisions {
		if r.revisions[i].ID == id {
			target = &r.revisions[i]
			break
		}
	}
	if target == nil {
		return Revision{}, fmt.Errorf("%w: revision %d", ErrRevisionNotFound, id)
	}
	if target.Version == r.spec.Template.Version {
		return Revision{}, ErrRollbackNoChange
	}
	if !force && !r.stuck {
		return Revision{}, ErrRollbackUnsafe
	}
	r.spec.Template = Template{Image: target.Image, Version: target.Version}
	rev := r.appendRevision(r.spec.Template, "rollback")
	r.rollbackActive = true
	r.rollbackTargetID = target.ID
	r.resetRolloutTracking()
	r.status.RollbackActive = true
	r.status.RollbackRevision = target.ID
	r.status.Stuck = false
	r.status.StuckReason = ""
	r.status.DesiredVersion = r.spec.Template.Version
	r.addEvent(EventRollbackStarted, fmt.Sprintf(
		"safe rollback to revision %d (%q); appended revision %d", target.ID, target.Version, rev.ID))
	return rev, nil
}

func (r *Reconciler) appendRevision(template Template, cause string) Revision {
	rev := Revision{
		ID:          len(r.revisions) + 1,
		Version:     template.Version,
		Image:       template.Image,
		CreatedTick: r.tick,
		Cause:       cause,
	}
	r.revisions = append(r.revisions, rev)
	r.desiredID = rev.ID
	return rev
}

func (r *Reconciler) resetRolloutTracking() {
	r.updateMarkers = map[int]int64{}
	r.unreadySince = map[int]int64{}
	r.stuck = false
	r.stuckReason = ""
}

// Reconcile executes one control-loop pass: observe the world, run PVC
// retention decisions, scale ordering, creation gates and rolling/rollback
// scheduling, then issue mutations through the Store.
func (r *Reconciler) Reconcile() (*Report, error) {
	if err := Normalize(&r.spec); err != nil {
		return nil, err
	}
	r.tick++

	pods, err := r.store.ListPods()
	if err != nil {
		return nil, fmt.Errorf("%w: list pods: %v", ErrReconcileFailed, err)
	}
	pvcs, err := r.store.ListPVCs()
	if err != nil {
		return nil, fmt.Errorf("%w: list pvcs: %v", ErrReconcileFailed, err)
	}

	podByOrd := make(map[int]PodView, len(pods))
	for _, pod := range pods {
		podByOrd[pod.Ordinal] = pod
	}
	pvcByOrd := make(map[int]PVCView, len(pvcs))
	for _, pvc := range pvcs {
		pvcByOrd[pvc.Ordinal] = pvc
	}

	report := &Report{Tick: r.tick}
	r.trackReadiness(podByOrd)
	r.updateStuck(podByOrd)

	if r.deleting {
		if err := r.reconcileDeletion(podByOrd, pvcByOrd, report); err != nil {
			return nil, err
		}
	} else {
		if err := r.reconcilePVCGC(podByOrd, pvcByOrd, report); err != nil {
			return nil, err
		}
		if err := r.reconcileScaleDown(podByOrd, report); err != nil {
			return nil, err
		}
		if err := r.reconcileScaleUp(podByOrd, pvcByOrd, report); err != nil {
			return nil, err
		}
		if r.spec.Update.Mode == RollingUpdateMode {
			if err := r.reconcileRollout(podByOrd, report); err != nil {
				return nil, err
			}
		}
		r.settleRollback(podByOrd)
	}

	r.status = r.buildStatus(podByOrd, pvcByOrd)
	report.Status = r.status
	return report, nil
}

// reconcilePVCGC reclaims PVCs whose replica ordinal has left the desired
// range. This is the whenScaled decision; a PVC is only reclaimed once its
// pod is fully gone so a still-running neighbor never loses its volume.
func (r *Reconciler) reconcilePVCGC(pods map[int]PodView, pvcs map[int]PVCView, report *Report) error {
	if r.spec.Retention.WhenScaled != DeletePVC {
		return nil
	}
	var doomed []int
	for ordinal := range pvcs {
		if ordinal < 0 || ordinal >= r.spec.Replicas {
			if _, podAlive := pods[ordinal]; !podAlive {
				doomed = append(doomed, ordinal)
			}
		}
	}
	sort.Sort(sort.Reverse(sort.IntSlice(doomed)))
	for _, ordinal := range doomed {
		if err := r.deletePVC(pvcs[ordinal], ReasonPVCRetention, report); err != nil {
			return err
		}
	}
	return nil
}

// reconcileScaleDown removes replicas beyond Replicas in descending ordinal
// order. OrderedReady deletes at most one replica per pass and waits for any
// in-flight termination; Parallel removes all excess replicas together.
func (r *Reconciler) reconcileScaleDown(pods map[int]PodView, report *Report) error {
	desired := r.spec.Replicas
	var excess []int
	for ordinal, pod := range pods {
		if ordinal >= desired && !pod.Deleting {
			excess = append(excess, ordinal)
		}
	}
	sort.Sort(sort.Reverse(sort.IntSlice(excess)))
	if len(excess) == 0 {
		return nil
	}

	if r.spec.Policy == OrderedReady {
		for _, pod := range pods {
			if pod.Deleting {
				return nil
			}
		}
		return r.deletePod(pods[excess[0]], ReasonScaleDown, report)
	}
	for _, ordinal := range excess {
		if err := r.deletePod(pods[ordinal], ReasonScaleDown, report); err != nil {
			return err
		}
	}
	return nil
}

// reconcileScaleUp creates missing ordinals 0..Replicas-1. OrderedReady only
// creates the smallest missing ordinal and blocks when its predecessor is not
// Ready; Parallel creates every missing replica in ascending order.
func (r *Reconciler) reconcileScaleUp(pods map[int]PodView, pvcs map[int]PVCView, report *Report) error {
	var missing []int
	for ordinal := 0; ordinal < r.spec.Replicas; ordinal++ {
		if _, exists := pods[ordinal]; !exists {
			missing = append(missing, ordinal)
		}
	}
	for _, ordinal := range missing {
		if r.spec.Policy == OrderedReady && ordinal > 0 {
			prev, ok := pods[ordinal-1]
			if !ok || prev.Deleting || !prev.Ready {
				break
			}
		}
		if err := r.ensurePVC(ordinal, pvcs, report); err != nil {
			return err
		}
		if err := r.createPod(ordinal, report); err != nil {
			return err
		}
		if r.spec.Policy == OrderedReady {
			break
		}
	}
	return nil
}

// reconcileRollout schedules proactive rebuilds for outdated replicas that
// pass the Partition boundary. Candidates are chosen highest-ordinal-first and
// the number of started-but-not-settled rebuilds is bounded by
// EffectiveMaxUnavailable. OrderedReady with the default cap of 1 therefore
// rebuilds strictly one at a time in reverse order with a Ready gate; an
// explicit cap enables bounded concurrent canary progress.
func (r *Reconciler) reconcileRollout(pods map[int]PodView, report *Report) error {
	partition := r.effectivePartition()
	capacity := r.spec.EffectiveMaxUnavailable()
	desiredVersion := r.spec.Template.Version

	for ordinal := range r.updateMarkers {
		pod, ok := pods[ordinal]
		if ok && !pod.Deleting && pod.Ready && pod.Revision == desiredVersion {
			delete(r.updateMarkers, ordinal)
		}
	}

	var candidates []int
	for ordinal, pod := range pods {
		if ordinal < 0 || ordinal >= r.spec.Replicas {
			continue
		}
		if ordinal < partition {
			continue
		}
		if pod.Deleting || pod.Revision == desiredVersion {
			continue
		}
		candidates = append(candidates, ordinal)
	}
	sort.Sort(sort.Reverse(sort.IntSlice(candidates)))

	inFlight := len(r.updateMarkers)
	reason := ReasonRollout
	if r.rollbackActive {
		reason = ReasonRollback
	}
	for _, ordinal := range candidates {
		if inFlight >= capacity {
			break
		}
		if err := r.deletePod(pods[ordinal], reason, report); err != nil {
			return err
		}
		r.updateMarkers[ordinal] = r.tick
		inFlight++
	}
	return nil
}

// reconcileDeletion drains the StatefulSet and then applies the WhenDeleted
// PVC decision. OrderedReady drains one ordinal per pass; Parallel drains all.
func (r *Reconciler) reconcileDeletion(pods map[int]PodView, pvcs map[int]PVCView, report *Report) error {
	var live []int
	terminating := false
	for ordinal, pod := range pods {
		if pod.Deleting {
			terminating = true
		} else {
			live = append(live, ordinal)
		}
	}
	sort.Sort(sort.Reverse(sort.IntSlice(live)))

	if r.spec.Policy == OrderedReady {
		if terminating {
			return nil
		}
		if len(live) > 0 {
			return r.deletePod(pods[live[0]], ReasonDeleteSTS, report)
		}
	} else {
		for _, ordinal := range live {
			if err := r.deletePod(pods[ordinal], ReasonDeleteSTS, report); err != nil {
				return err
			}
		}
	}

	if len(pods) != 0 {
		return nil
	}

	if r.spec.Retention.WhenDeleted == DeletePVC && len(pvcs) > 0 {
		var ordinals []int
		for ordinal := range pvcs {
			ordinals = append(ordinals, ordinal)
		}
		sort.Sort(sort.Reverse(sort.IntSlice(ordinals)))
		for _, ordinal := range ordinals {
			if err := r.deletePVC(pvcs[ordinal], ReasonPVCRetention, report); err != nil {
				return err
			}
		}
		r.addEvent(EventPVCRetention, fmt.Sprintf(
			"whenDeleted=Delete: reclaimed %d PVC(s)", len(ordinals)))
		return nil
	}
	if r.spec.Retention.WhenDeleted == RetainPVC && !r.retainEventSent {
		r.retainEventSent = true
		r.addEvent(EventPVCRetention, fmt.Sprintf(
			"whenDeleted=Retain: keeping %d PVC(s)", len(pvcs)))
	}
	return nil
}

// settleRollback clears rollback mode once every replica is Ready on the
// restored template and no rebuild is in flight.
func (r *Reconciler) settleRollback(pods map[int]PodView) {
	if !r.rollbackActive {
		return
	}
	version := r.spec.Template.Version
	for ordinal := 0; ordinal < r.spec.Replicas; ordinal++ {
		pod, ok := pods[ordinal]
		if !ok || pod.Deleting || !pod.Ready || pod.Revision != version {
			return
		}
	}
	if len(r.updateMarkers) != 0 {
		return
	}
	r.rollbackActive = false
	r.addEvent(EventRollbackCompleted, fmt.Sprintf(
		"rollback to %q converged at tick %d; all %d replica(s) Ready",
		version, r.tick, r.spec.Replicas))
}

func (r *Reconciler) trackReadiness(pods map[int]PodView) {
	desired := r.spec.Template.Version
	for ordinal, pod := range pods {
		if pod.Revision == desired && !pod.Ready && !pod.Deleting {
			if _, seen := r.unreadySince[ordinal]; !seen {
				r.unreadySince[ordinal] = r.tick
			}
			continue
		}
		delete(r.unreadySince, ordinal)
	}
}

func (r *Reconciler) updateStuck(pods map[int]PodView) {
	if r.deleting || r.spec.Update.Mode != RollingUpdateMode || !r.rolloutPending(pods) {
		r.stuck = false
		r.stuckReason = ""
		return
	}
	threshold := r.spec.StuckAfterTicks
	stuck := false
	reason := ""
	for ordinal, since := range r.unreadySince {
		if r.tick-since >= threshold {
			stuck = true
			reason = fmt.Sprintf(
				"ordinal %d remains not Ready on revision %q for %d ticks (threshold %d)",
				ordinal, r.spec.Template.Version, r.tick-since, threshold)
			break
		}
	}
	if stuck && !r.stuck {
		r.addEvent(EventStuck, reason)
	}
	r.stuck = stuck
	r.stuckReason = reason
}

func (r *Reconciler) rolloutPending(pods map[int]PodView) bool {
	if len(r.updateMarkers) > 0 {
		return true
	}
	partition := r.effectivePartition()
	version := r.spec.Template.Version
	for ordinal, pod := range pods {
		if ordinal < 0 || ordinal >= r.spec.Replicas {
			continue
		}
		if ordinal < partition {
			continue
		}
		if pod.Revision != version {
			return true
		}
	}
	return false
}

func (r *Reconciler) effectivePartition() int {
	if r.rollbackActive {
		return 0
	}
	return r.spec.PartitionValue()
}

func (r *Reconciler) buildStatus(pods map[int]PodView, pvcs map[int]PVCView) Status {
	status := Status{
		Tick:                 r.tick,
		Replicas:             r.spec.Replicas,
		Policy:               r.spec.Policy,
		UpdateMode:           r.spec.Update.Mode,
		Partition:            r.spec.PartitionValue(),
		ConfiguredMaxUnavail: r.spec.Update.RollingUpdate.MaxUnavailable,
		EffectiveMaxUnavail:  r.spec.EffectiveMaxUnavailable(),
		DesiredVersion:       r.spec.Template.Version,
		PodCount:             len(pods),
		PVCCount:             len(pvcs),
		RollbackActive:       r.rollbackActive,
		RollbackRevision:     r.rollbackTargetID,
		Stuck:                r.stuck,
		StuckReason:          r.stuckReason,
		Deleting:             r.deleting,
	}
	for _, pod := range pods {
		if pod.Ready {
			status.ReadyReplicas++
		}
		if pod.Ready && pod.Revision == r.spec.Template.Version {
			status.UpdatedReady++
		}
		if pod.Deleting {
			status.Terminating++
		}
	}
	if r.deleting {
		status.DeletionComplete = len(pods) == 0 &&
			(r.spec.Retention.WhenDeleted == RetainPVC || len(pvcs) == 0)
	} else {
		status.RolloutActive = r.rolloutPending(pods)
	}
	return status
}

func (r *Reconciler) addRecord(record ActionRecord) ActionRecord {
	r.seq++
	record.Seq = r.seq
	record.Tick = r.tick
	r.trace = append(r.trace, record)
	return record
}

func (r *Reconciler) addEvent(kind, message string) {
	r.events = append(r.events, Event{Tick: r.tick, Kind: kind, Message: message})
}

func (r *Reconciler) deletePod(pod PodView, reason string, report *Report) error {
	if err := r.store.DeletePod(pod.Ordinal); err != nil {
		return fmt.Errorf("%w: delete pod %d: %v", ErrReconcileFailed, pod.Ordinal, err)
	}
	record := r.addRecord(ActionRecord{
		Kind:     ActionDeletePod,
		Ordinal:  pod.Ordinal,
		Name:     PodName(r.spec.Name, pod.Ordinal),
		Revision: pod.Revision,
		Reason:   reason,
	})
	report.Actions = append(report.Actions, record)
	return nil
}

func (r *Reconciler) createPod(ordinal int, report *Report) error {
	spec := PodSpec{
		Ordinal:    ordinal,
		Name:       PodName(r.spec.Name, ordinal),
		Template:   r.spec.Template,
		RevisionID: r.desiredID,
		PVCName:    PVCName(r.spec.VolumeName, r.spec.Name, ordinal),
	}
	if err := r.store.CreatePod(spec); err != nil {
		return fmt.Errorf("%w: create pod %d: %v", ErrReconcileFailed, ordinal, err)
	}
	record := r.addRecord(ActionRecord{
		Kind:     ActionCreatePod,
		Ordinal:  ordinal,
		Name:     spec.Name,
		Revision: r.spec.Template.Version,
		Reason:   ReasonCreate,
	})
	report.Actions = append(report.Actions, record)
	return nil
}

func (r *Reconciler) ensurePVC(ordinal int, existing map[int]PVCView, report *Report) error {
	if _, ok := existing[ordinal]; ok {
		return nil
	}
	name := PVCName(r.spec.VolumeName, r.spec.Name, ordinal)
	spec := PVCSpec{Name: name, Ordinal: ordinal, VolumeName: r.spec.VolumeName}
	if err := r.store.CreatePVC(spec); err != nil {
		return fmt.Errorf("%w: create PVC %s: %v", ErrReconcileFailed, name, err)
	}
	record := r.addRecord(ActionRecord{
		Kind:    ActionCreatePVC,
		Ordinal: ordinal,
		Name:    name,
		Reason:  ReasonCreate,
	})
	report.Actions = append(report.Actions, record)
	return nil
}

func (r *Reconciler) deletePVC(pvc PVCView, reason string, report *Report) error {
	if err := r.store.DeletePVC(pvc.Name); err != nil {
		return fmt.Errorf("%w: delete PVC %s: %v", ErrReconcileFailed, pvc.Name, err)
	}
	record := r.addRecord(ActionRecord{
		Kind:    ActionDeletePVC,
		Ordinal: pvc.Ordinal,
		Name:    pvc.Name,
		Reason:  reason,
	})
	report.Actions = append(report.Actions, record)
	return nil
}
