package statefulset

import (
	"errors"
	"fmt"
	"sort"
	"testing"
)

// fakeStore is a minimal Store with immediate deletion and scriptable
// readiness, used for core state-machine unit tests without the sim package.
type fakeStore struct {
	pods       map[int]PodView
	pvcs       map[string]PVCView
	ready      map[int]bool
	podCreates []PodSpec
	podDeletes []int
	pvcCreates []PVCSpec
	pvcDeletes []string
}

func newFakeStore() *fakeStore {
	return &fakeStore{
		pods:  map[int]PodView{},
		pvcs:  map[string]PVCView{},
		ready: map[int]bool{},
	}
}

func (f *fakeStore) ListPods() ([]PodView, error) {
	out := make([]PodView, 0, len(f.pods))
	for ordinal, pod := range f.pods {
		pod.Ready = f.ready[ordinal]
		out = append(out, pod)
	}
	sort.Slice(out, func(i, j int) bool { return out[i].Ordinal < out[j].Ordinal })
	return out, nil
}

func (f *fakeStore) ListPVCs() ([]PVCView, error) {
	out := make([]PVCView, 0, len(f.pvcs))
	for _, pvc := range f.pvcs {
		out = append(out, pvc)
	}
	sort.Slice(out, func(i, j int) bool { return out[i].Ordinal < out[j].Ordinal })
	return out, nil
}

func (f *fakeStore) CreatePod(spec PodSpec) error {
	f.podCreates = append(f.podCreates, spec)
	f.pods[spec.Ordinal] = PodView{
		Ordinal:    spec.Ordinal,
		Name:       spec.Name,
		Revision:   spec.Template.Version,
		RevisionID: spec.RevisionID,
		Phase:      PodPending,
		PVCName:    spec.PVCName,
	}
	return nil
}

func (f *fakeStore) DeletePod(ordinal int) error {
	f.podDeletes = append(f.podDeletes, ordinal)
	delete(f.pods, ordinal)
	return nil
}

func (f *fakeStore) CreatePVC(spec PVCSpec) error {
	f.pvcCreates = append(f.pvcCreates, spec)
	f.pvcs[spec.Name] = PVCView{Name: spec.Name, Ordinal: spec.Ordinal, VolumeName: spec.VolumeName, Bound: true}
	return nil
}

func (f *fakeStore) DeletePVC(name string) error {
	f.pvcDeletes = append(f.pvcDeletes, name)
	delete(f.pvcs, name)
	return nil
}

var _ Store = (*fakeStore)(nil)

// reconcileAndMarkReady runs one pass and marks every existing pod Ready,
// modeling a cluster where readiness converges within a tick.
func reconcileAndMarkReady(t *testing.T, r *Reconciler, f *fakeStore) {
	t.Helper()
	if _, err := r.Reconcile(); err != nil {
		t.Fatalf("Reconcile: %v", err)
	}
	for ordinal := range f.pods {
		f.ready[ordinal] = true
	}
}

func orderedSpec(name string, replicas int) Spec {
	return Spec{
		Name:     name,
		Replicas: replicas,
		Policy:   OrderedReady,
		Update:   UpdateStrategy{Mode: RollingUpdateMode},
		Template: Template{Image: name + ":v1", Version: "v1"},
	}
}

func TestNormalizeValidation(t *testing.T) {
	negativePartition := -1
	tests := []struct {
		name string
		spec Spec
		want error
	}{
		{"missing name", Spec{Template: Template{Version: "v1"}}, ErrInvalidSpec},
		{"negative replicas", Spec{Name: "x", Replicas: -1}, ErrInvalidSpec},
		{"bad policy", Spec{Name: "x", Policy: "Bogus"}, ErrInvalidSpec},
		{"bad update mode", Spec{Name: "x", Update: UpdateStrategy{Mode: "Bogus"}}, ErrInvalidSpec},
		{"negative partition", Spec{Name: "x", Update: UpdateStrategy{RollingUpdate: RollingUpdateSpec{Partition: &negativePartition}}}, ErrInvalidSpec},
		{"negative maxUnavailable", Spec{Name: "x", Update: UpdateStrategy{RollingUpdate: RollingUpdateSpec{MaxUnavailable: -1}}}, ErrInvalidSpec},
		{"bad whenScaled", Spec{Name: "x", Retention: PVCRetentionPolicy{WhenScaled: "Bogus"}}, ErrInvalidSpec},
		{"bad whenDeleted", Spec{Name: "x", Retention: PVCRetentionPolicy{WhenDeleted: "Bogus"}}, ErrInvalidSpec},
	}
	for _, tc := range tests {
		t.Run(tc.name, func(t *testing.T) {
			err := Normalize(&tc.spec)
			if !errors.Is(err, ErrInvalidSpec) {
				t.Fatalf("want ErrInvalidSpec, got %v", err)
			}
		})
	}

	spec := Spec{Name: "ok"}
	if err := Normalize(&spec); err != nil {
		t.Fatalf("Normalize defaults: %v", err)
	}
	if spec.Policy != OrderedReady || spec.Update.Mode != RollingUpdateMode {
		t.Fatalf("defaults not applied: policy=%q mode=%q", spec.Policy, spec.Update.Mode)
	}
	if spec.Retention.WhenScaled != RetainPVC || spec.Retention.WhenDeleted != RetainPVC {
		t.Fatalf("retention defaults should be Retain, got %+v", spec.Retention)
	}
	if spec.VolumeName != DefaultVolumeName || spec.Template.Version != "v1" {
		t.Fatalf("volume/version defaults wrong: %q %q", spec.VolumeName, spec.Template.Version)
	}
	if got := (Spec{Policy: OrderedReady}).EffectiveMaxUnavailable(); got != 1 {
		t.Fatalf("OrderedReady default cap = %d, want 1", got)
	}
	if got := (Spec{Policy: Parallel}).EffectiveMaxUnavailable(); got != UnboundedConcurrency {
		t.Fatalf("Parallel default cap = %d, want unbounded", got)
	}
}

func TestOrderedReadyScaleUpGateAndScaleDownOrder(t *testing.T) {
	store := newFakeStore()
	r, err := NewReconciler(orderedSpec("web", 0), store)
	if err != nil {
		t.Fatal(err)
	}
	if err := r.UpdateSpec(func(s *Spec) { s.Replicas = 3 }); err != nil {
		t.Fatal(err)
	}

	for i := 0; i < 3; i++ {
		reconcileAndMarkReady(t, r, store)
	}
	if got := OrdinalsOf(r.Trace(), ActionCreatePod, ""); !IntsEqual(got, []int{0, 1, 2}) {
		t.Fatalf("create order = %v, want [0 1 2]", got)
	}
	if got := OrdinalsOf(r.Trace(), ActionCreatePVC, ""); !IntsEqual(got, []int{0, 1, 2}) {
		t.Fatalf("pvc create order = %v, want [0 1 2]", got)
	}

	if err := r.UpdateSpec(func(s *Spec) { s.Replicas = 1 }); err != nil {
		t.Fatal(err)
	}
	reconcileAndMarkReady(t, r, store) // deletes ordinal 2
	reconcileAndMarkReady(t, r, store) // deletes ordinal 1
	if got := OrdinalsOf(r.Trace(), ActionDeletePod, ReasonScaleDown); !IntsEqual(got, []int{2, 1}) {
		t.Fatalf("scale-down delete order = %v, want [2 1]", got)
	}
	if len(store.pvcs) != 3 {
		t.Fatalf("whenScaled=Retain must keep all PVCs, got %d", len(store.pvcs))
	}
	if len(store.pvcDeletes) != 0 {
		t.Fatalf("Retain policy must not delete PVCs, got %v", store.pvcDeletes)
	}
}

func TestWhenScaledDeleteReclaimsPVCAfterPodGone(t *testing.T) {
	store := newFakeStore()
	spec := orderedSpec("vol", 2)
	spec.Retention.WhenScaled = DeletePVC
	r, err := NewReconciler(spec, store)
	if err != nil {
		t.Fatal(err)
	}
	for i := 0; i < 2; i++ {
		reconcileAndMarkReady(t, r, store)
	}

	if err := r.UpdateSpec(func(s *Spec) { s.Replicas = 0 }); err != nil {
		t.Fatal(err)
	}
	if _, err := r.Reconcile(); err != nil { // deletes pod 1 only (single step)
		t.Fatal(err)
	}
	if got := OrdinalsOf(r.Trace(), ActionDeletePod, ReasonScaleDown); !IntsEqual(got, []int{1}) {
		t.Fatalf("first scale-down step should delete [1], got %v", got)
	}
	if len(store.pvcDeletes) != 0 {
		t.Fatalf("PVC-1 must wait until pod is gone; deletes=%v", store.pvcDeletes)
	}

	if _, err := r.Reconcile(); err != nil { // GC PVC-1 + delete pod 0
		t.Fatal(err)
	}
	if got := store.pvcDeletes; !IntsEqual(ordinalNamesToOrdinals(got), []int{1}) {
		t.Fatalf("PVC deletes after second pass = %v", got)
	}
	if got := OrdinalsOf(r.Trace(), ActionDeletePod, ReasonScaleDown); !IntsEqual(got, []int{1, 0}) {
		t.Fatalf("pod delete order = %v, want [1 0]", got)
	}

	if _, err := r.Reconcile(); err != nil { // GC PVC-0
		t.Fatal(err)
	}
	if got := store.pvcDeletes; len(got) != 2 || got[0] != PVCName("data", "vol", 1) || got[1] != PVCName("data", "vol", 0) {
		t.Fatalf("PVC delete names = %v, want [%s %s]", got, PVCName("data", "vol", 1), PVCName("data", "vol", 0))
	}
}

func ordinalNamesToOrdinals(names []string) []int {
	out := make([]int, 0, len(names))
	for _, name := range names {
		var ordinal int
		_, err := fmt.Sscanf(name, "data-vol-%d", &ordinal)
		if err != nil {
			panic(err)
		}
		out = append(out, ordinal)
	}
	return out
}

func TestPartitionRolloutOrderAndGate(t *testing.T) {
	store := newFakeStore()
	partition := 2
	spec := orderedSpec("canary", 4)
	spec.Update.RollingUpdate.Partition = &partition
	r, err := NewReconciler(spec, store)
	if err != nil {
		t.Fatal(err)
	}
	for i := 0; i < 4; i++ {
		reconcileAndMarkReady(t, r, store)
	}

	if err := r.UpdateSpec(func(s *Spec) { s.Template.Version = "v2" }); err != nil {
		t.Fatal(err)
	}
	if _, err := r.Reconcile(); err != nil { // wave 1: delete ordinal 3
		t.Fatal(err)
	}
	if got := OrdinalsOf(r.Trace(), ActionDeletePod, ReasonRollout); !IntsEqual(got, []int{3}) {
		t.Fatalf("P=2 first rollout delete = %v, want [3]", got)
	}
	if _, err := r.Reconcile(); err != nil { // recreate pod 3 with v2
		t.Fatal(err)
	}
	if last := store.podCreates[len(store.podCreates)-1]; last.Ordinal != 3 || last.Template.Version != "v2" {
		t.Fatalf("recreate spec = %+v, want ordinal 3 v2", last)
	}
	store.ready[3] = true
	if _, err := r.Reconcile(); err != nil { // pod3 ready -> delete ordinal 2
		t.Fatal(err)
	}
	if got := OrdinalsOf(r.Trace(), ActionDeletePod, ReasonRollout); !IntsEqual(got, []int{3, 2}) {
		t.Fatalf("rollout delete order = %v, want [3 2]", got)
	}
	if got := OrdinalsOf(r.Trace(), ActionDeletePod, ""); len(got) != 2 {
		t.Fatalf("ordinals 0/1 below partition must never be deleted, all deletes=%v", got)
	}
}

func TestOnDeleteDoesNotProactivelyRoll(t *testing.T) {
	store := newFakeStore()
	spec := orderedSpec("ondel", 2)
	spec.Update.Mode = OnDeleteMode
	r, err := NewReconciler(spec, store)
	if err != nil {
		t.Fatal(err)
	}
	for i := 0; i < 2; i++ {
		reconcileAndMarkReady(t, r, store)
	}
	if err := r.UpdateSpec(func(s *Spec) { s.Template.Version = "v2" }); err != nil {
		t.Fatal(err)
	}
	for i := 0; i < 3; i++ {
		if _, err := r.Reconcile(); err != nil {
			t.Fatal(err)
		}
	}
	if len(OrdinalsOf(r.Trace(), ActionDeletePod, "")) != 0 {
		t.Fatalf("OnDelete must not issue controller deletes, trace=%v", r.Trace())
	}
	for ordinal, pod := range store.pods {
		if pod.Revision != "v1" {
			t.Fatalf("pod %d unexpectedly updated to %q", ordinal, pod.Revision)
		}
	}

	if err := store.DeletePod(0); err != nil { // out-of-band failure
		t.Fatal(err)
	}
	if _, err := r.Reconcile(); err != nil {
		t.Fatal(err)
	}
	last := store.podCreates[len(store.podCreates)-1]
	if last.Ordinal != 0 || last.Template.Version != "v2" {
		t.Fatalf("failed pod should be recreated on desired v2, got %+v", last)
	}
}

func TestRollbackSafetyAndHistory(t *testing.T) {
	store := newFakeStore()
	r, err := NewReconciler(orderedSpec("rb", 1), store)
	if err != nil {
		t.Fatal(err)
	}

	if _, err := r.RollbackPrevious(false); !errors.Is(err, ErrNoPreviousRevision) {
		t.Fatalf("fresh rollback err = %v, want ErrNoPreviousRevision", err)
	}
	if err := r.UpdateSpec(func(s *Spec) { s.Template.Version = "v2-bad" }); err != nil {
		t.Fatal(err)
	}
	if _, err := r.RollbackPrevious(false); !errors.Is(err, ErrRollbackUnsafe) {
		t.Fatalf("healthy rollout rollback err = %v, want ErrRollbackUnsafe", err)
	}
	if _, err := r.RollbackToRevision(99, true); !errors.Is(err, ErrRevisionNotFound) {
		t.Fatalf("unknown revision err = %v, want ErrRevisionNotFound", err)
	}
	if _, err := r.RollbackToRevision(2, true); !errors.Is(err, ErrRollbackNoChange) {
		t.Fatalf("rollback to current err = %v, want ErrRollbackNoChange", err)
	}

	rev, err := r.RollbackPrevious(true)
	if err != nil {
		t.Fatalf("forced rollback: %v", err)
	}
	if rev.ID != 3 || rev.Version != "v1" || rev.Cause != "rollback" {
		t.Fatalf("rollback revision = %+v, want ID3 v1 rollback", rev)
	}
	if r.Spec().Template.Version != "v1" || !r.Status().RollbackActive {
		t.Fatalf("spec/status not restored: version=%q status=%+v", r.Spec().Template.Version, r.Status())
	}
	if !hasEventKind(r.Events(), EventRollbackStarted) {
		t.Fatal("missing RollbackStarted event")
	}

	// A stuck rollout is allowed to roll back without force.
	store2 := newFakeStore()
	r2, err := NewReconciler(orderedSpec("rb2", 1), store2)
	if err != nil {
		t.Fatal(err)
	}
	if err := r2.UpdateSpec(func(s *Spec) { s.Template.Version = "v2-bad" }); err != nil {
		t.Fatal(err)
	}
	r2.stuck = true
	r2.stuckReason = "injected"
	if _, err := r2.RollbackPrevious(false); err != nil {
		t.Fatalf("stuck rollback should be allowed: %v", err)
	}
}

func TestDeleteStatefulSetWhenDeletedDecisions(t *testing.T) {
	store := newFakeStore()
	spec := orderedSpec("gone", 2)
	spec.Retention.WhenDeleted = DeletePVC
	r, err := NewReconciler(spec, store)
	if err != nil {
		t.Fatal(err)
	}
	for i := 0; i < 2; i++ {
		reconcileAndMarkReady(t, r, store)
	}
	r.DeleteStatefulSet()
	if _, err := r.Reconcile(); err != nil { // delete highest ordinal
		t.Fatal(err)
	}
	if got := OrdinalsOf(r.Trace(), ActionDeletePod, ReasonDeleteSTS); !IntsEqual(got, []int{1}) {
		t.Fatalf("deletion first step = %v, want [1]", got)
	}
	if _, err := r.Reconcile(); err != nil { // delete ordinal 0
		t.Fatal(err)
	}
	if _, err := r.Reconcile(); err != nil { // pods empty -> reclaim PVCs
		t.Fatal(err)
	}
	if got := OrdinalsOf(r.Trace(), ActionDeletePVC, ""); !IntsEqual(got, []int{1, 0}) {
		t.Fatalf("whenDeleted=Delete PVC order = %v, want [1 0]", got)
	}
	if _, err := r.Reconcile(); err != nil { // next pass observes reclaimed PVCs
		t.Fatal(err)
	}
	if !r.Status().DeletionComplete {
		t.Fatalf("DeletionComplete should be true, status=%+v", r.Status())
	}
}

func TestInvariantCheckers(t *testing.T) {
	timeline := []TimelineTick{{
		Tick: 1,
		Pods: []PodView{{Ordinal: 0, Ready: true}},
		Actions: []ActionRecord{
			{Kind: ActionCreatePod, Ordinal: 0, Tick: 1},
			{Kind: ActionCreatePod, Ordinal: 1, Tick: 1}, // pod 1 gate: pod0 ready -> OK
		},
	}}
	if violations := CheckOrderedCreateGate(timeline); len(violations) != 0 {
		t.Fatalf("gate should pass: %v", violations)
	}
	badGate := []TimelineTick{{
		Tick:    2,
		Pods:    []PodView{{Ordinal: 0, Ready: false}},
		Actions: []ActionRecord{{Kind: ActionCreatePod, Ordinal: 1, Tick: 2}},
	}}
	if violations := CheckOrderedCreateGate(badGate); len(violations) != 1 {
		t.Fatalf("want 1 gate violation, got %v", violations)
	}

	if violations := CheckDescendingDeleteOrder([]ActionRecord{
		{Kind: ActionDeletePod, Ordinal: 3}, {Kind: ActionDeletePod, Ordinal: 2}, {Kind: ActionDeletePod, Ordinal: 1},
	}); len(violations) != 0 {
		t.Fatalf("descending sequence flagged: %v", violations)
	}
	if violations := CheckDescendingDeleteOrder([]ActionRecord{
		{Kind: ActionDeletePod, Ordinal: 2}, {Kind: ActionDeletePod, Ordinal: 3},
	}); len(violations) != 1 {
		t.Fatalf("out-of-order delete should violate, got %v", violations)
	}

	boundaryPods := []PodView{
		{Ordinal: 0, Revision: "v1", Ready: true},
		{Ordinal: 1, Revision: "v1", Ready: true},
		{Ordinal: 2, Revision: "v2", Ready: true},
		{Ordinal: 3, Revision: "v2", Ready: true},
	}
	if violations := CheckRevisionBoundary(boundaryPods, 2, "v2", "v1"); len(violations) != 0 {
		t.Fatalf("boundary should hold: %v", violations)
	}
	wrong := append([]PodView(nil), boundaryPods...)
	wrong[1].Revision = "v2"
	if violations := CheckRevisionBoundary(wrong, 2, "v2", "v1"); len(violations) != 1 {
		t.Fatalf("boundary mismatch should violate, got %v", violations)
	}

	parallelTicks := []TimelineTick{{Actions: []ActionRecord{
		{Kind: ActionCreatePod, Ordinal: 2},
		{Kind: ActionCreatePod, Ordinal: 1},
	}}}
	if violations := CheckParallelCreateOrder(parallelTicks); len(violations) != 1 {
		t.Fatalf("parallel ascending check should flag, got %v", violations)
	}
}

func hasEventKind(events []Event, kind string) bool {
	for _, event := range events {
		if event.Kind == kind {
			return true
		}
	}
	return false
}
