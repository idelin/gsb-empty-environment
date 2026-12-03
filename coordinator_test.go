package snapshotcoord_test

import (
	"context"
	"errors"
	"fmt"
	"slices"
	"sync"
	"testing"
	"time"

	snapshotcoord "prescreen.local/ps-a8844c6ff8"
)

type recordingCSI struct {
	mu           sync.Mutex
	createCalls  int
	deleteCalls  int
	failDeletes  int
	deleted      map[string]bool
	created      []snapshotcoord.CreateSnapshotRequest
	createResult *snapshotcoord.CreateSnapshotResult
	createErr    error
	deleteAlways error
}

func newRecordingCSI(failDeletes int) *recordingCSI {
	return &recordingCSI{
		failDeletes: failDeletes,
		deleted:     make(map[string]bool),
	}
}

func (d *recordingCSI) CreateSnapshot(_ context.Context, request snapshotcoord.CreateSnapshotRequest) (snapshotcoord.CreateSnapshotResult, error) {
	d.mu.Lock()
	defer d.mu.Unlock()
	d.createCalls++
	d.created = append(d.created, request)
	if d.createErr != nil {
		return snapshotcoord.CreateSnapshotResult{}, d.createErr
	}
	if d.createResult != nil {
		return *d.createResult, nil
	}
	return snapshotcoord.CreateSnapshotResult{
		SnapshotHandle:   "dynamic-csi-handle",
		ReadyToUse:       true,
		CreationTime:     time.Date(2026, 12, 4, 1, 2, 3, 0, time.UTC),
		RestoreSizeBytes: 4096,
	}, nil
}

func (d *recordingCSI) DeleteSnapshot(_ context.Context, snapshotID string) error {
	d.mu.Lock()
	defer d.mu.Unlock()
	d.deleteCalls++
	if d.failDeletes > 0 {
		d.failDeletes--
		return errors.New("CSI DeleteSnapshot transient unavailable")
	}
	if d.deleteAlways != nil {
		return d.deleteAlways
	}
	d.deleted[snapshotID] = true
	return nil
}

func (d *recordingCSI) Counts() (int, int) {
	d.mu.Lock()
	defer d.mu.Unlock()
	return d.createCalls, d.deleteCalls
}

func (d *recordingCSI) WasDeleted(handle string) bool {
	d.mu.Lock()
	defer d.mu.Unlock()
	return d.deleted[handle]
}

type finalizerTrail struct {
	mu       sync.Mutex
	events   []snapshotcoord.FinalizerEvent
	removals []string
}

func newFinalizerTrail() *finalizerTrail {
	return &finalizerTrail{}
}

func (t *finalizerTrail) observer(event snapshotcoord.FinalizerEvent) {
	t.mu.Lock()
	defer t.mu.Unlock()
	t.events = append(t.events, event)
	if event.Action == snapshotcoord.FinalizerRemoved {
		t.removals = append(t.removals, event.Finalizer)
	}
}

func (t *finalizerTrail) RemovalFinalizers() []string {
	t.mu.Lock()
	defer t.mu.Unlock()
	return slices.Clone(t.removals)
}

func testCoordinator(
	t *testing.T,
	driver *recordingCSI,
	options ...snapshotcoord.Option,
) (*snapshotcoord.Coordinator, *snapshotcoord.MemoryStore, *recordingCSI) {
	t.Helper()
	store := snapshotcoord.NewMemoryStore()
	retry := snapshotcoord.RetryPolicy{
		InitialInterval: time.Millisecond,
		MaxInterval:     8 * time.Millisecond,
		Multiplier:      2,
	}
	allOptions := append([]snapshotcoord.Option{snapshotcoord.WithRetryPolicy(retry)}, options...)
	coordinator := snapshotcoord.NewCoordinator(store, driver, allOptions...)
	return coordinator, store, driver
}

func seedStaticPair(
	t *testing.T,
	store *snapshotcoord.MemoryStore,
	namespace, snapshotName, snapshotUID, contentName, handle string,
	policy snapshotcoord.DeletionPolicy,
	ready bool,
) (*snapshotcoord.VolumeSnapshot, *snapshotcoord.VolumeSnapshotContent) {
	t.Helper()
	creationTime := time.Now().UTC()
	snapshot := &snapshotcoord.VolumeSnapshot{
		Meta: snapshotcoord.ObjectMeta{
			Namespace: namespace,
			Name:      snapshotName,
			UID:       snapshotUID,
		},
		Spec: snapshotcoord.VolumeSnapshotSpec{
			Source: snapshotcoord.VolumeSnapshotSource{
				VolumeSnapshotContentName: contentName,
			},
		},
	}
	content := &snapshotcoord.VolumeSnapshotContent{
		Meta: snapshotcoord.ObjectMeta{
			Name: contentName,
			UID:  "content-uid-" + contentName,
		},
		Spec: snapshotcoord.VolumeSnapshotContentSpec{
			Driver:         "fake.csi",
			DeletionPolicy: policy,
			VolumeSnapshotRef: snapshotcoord.VolumeSnapshotRef{
				Namespace: namespace,
				Name:      snapshotName,
				UID:       snapshotUID,
			},
			SourceHandle: handle,
		},
		Status: snapshotcoord.VolumeSnapshotContentStatus{
			SnapshotHandle:   handle,
			ReadyToUse:       ready,
			CreationTime:     &creationTime,
			RestoreSizeBytes: 2048,
		},
	}
	if err := store.PutVolumeSnapshot(snapshot); err != nil {
		t.Fatalf("seed snapshot: %v", err)
	}
	if err := store.PutVolumeSnapshotContent(content); err != nil {
		t.Fatalf("seed content: %v", err)
	}
	return snapshot, content
}

func mustNoErr(t *testing.T, err error) {
	t.Helper()
	if err != nil {
		t.Fatalf("unexpected error: %v", err)
	}
}

func mustErrorIs(t *testing.T, err error, target error) {
	t.Helper()
	if err == nil {
		t.Fatalf("expected error wrapping %v, got nil", target)
	}
	if !errors.Is(err, target) {
		t.Fatalf("expected error wrapping %v, got %v", target, err)
	}
}

func assertFinalizersExactly(t *testing.T, meta snapshotcoord.ObjectMeta, want ...string) {
	t.Helper()
	if !slices.Equal(meta.Finalizers, want) {
		t.Fatalf("finalizers = %v, want %v", meta.Finalizers, want)
	}
}

func TestFinalizerNamesMatchContract(t *testing.T) {
	if got := snapshotcoord.FinalizerVolumeSnapshotBoundProtection; got != "volumesnapshot-bound-protection" {
		t.Fatalf("bound finalizer = %q", got)
	}
	if got := snapshotcoord.FinalizerVolumeSnapshotAsSourceProtection; got != "volumesnapshot-as-source-protection" {
		t.Fatalf("as-source finalizer = %q", got)
	}
	if got := snapshotcoord.FinalizerVolumeSnapshotContentBoundProtection; got != "volumesnapshotcontent-bound-protection" {
		t.Fatalf("content-bound finalizer = %q", got)
	}
}

func TestStaticBindingBlocksCrossNamespaceTakeover(t *testing.T) {
	ctx := context.Background()
	driver := newRecordingCSI(0)
	trail := newFinalizerTrail()
	coordinator, store, _ := testCoordinator(t, driver, snapshotcoord.WithFinalizerObserver(trail.observer))

	const (
		victimNamespace = "tenant-a"
		victimName      = "ledger-snapshot"
		victimUID       = "vs-victim-uid"
		contentName     = "content-stolen-ledger"
		physicalHandle  = "physical-secret-snapshot"
	)
	seedStaticPair(t, store, victimNamespace, victimName, victimUID, contentName, physicalHandle,
		snapshotcoord.DeletionPolicyDelete, true)

	attacker := &snapshotcoord.VolumeSnapshot{
		Meta: snapshotcoord.ObjectMeta{
			Namespace: "tenant-b",
			Name:      victimName,
			UID:       "vs-attacker-uid",
		},
		Spec: snapshotcoord.VolumeSnapshotSpec{
			Source: snapshotcoord.VolumeSnapshotSource{VolumeSnapshotContentName: contentName},
		},
	}
	mustNoErr(t, store.PutVolumeSnapshot(attacker))

	_, err := coordinator.BindStatic(ctx, "tenant-b", victimName, contentName)
	mustErrorIs(t, err, snapshotcoord.ErrStaticBindingMismatch)

	var mismatch *snapshotcoord.BindingMismatchError
	if !errors.As(err, &mismatch) {
		t.Fatalf("expected BindingMismatchError, got %T: %v", err, err)
	}
	if mismatch.Field != "spec.volumeSnapshotRef.namespace" {
		t.Fatalf("mismatch field = %q, want spec.volumeSnapshotRef.namespace", mismatch.Field)
	}

	attackerAfter, err := store.GetVolumeSnapshot("tenant-b", victimName)
	mustNoErr(t, err)
	if attackerAfter.Status.BoundVolumeSnapshotContentName != "" {
		t.Fatalf("attacker status was bound to %q after rejected takeover", attackerAfter.Status.BoundVolumeSnapshotContentName)
	}
	if len(attackerAfter.Meta.Finalizers) != 0 {
		t.Fatalf("attacker received finalizers after rejected binding: %v", attackerAfter.Meta.Finalizers)
	}

	contentAfterReject, err := store.GetVolumeSnapshotContent(contentName)
	mustNoErr(t, err)
	if contentAfterReject.Spec.VolumeSnapshotRef.UID != victimUID {
		t.Fatalf("Content reverse UID changed to %q", contentAfterReject.Spec.VolumeSnapshotRef.UID)
	}
	if contentAfterReject.Meta.HasFinalizer(snapshotcoord.FinalizerVolumeSnapshotContentBoundProtection) {
		t.Fatal("rejected Content received bound-protection finalizer")
	}

	forgedAttacker := &snapshotcoord.VolumeSnapshot{
		Meta:   attackerAfter.Meta,
		Status: snapshotcoord.VolumeSnapshotStatus{BoundVolumeSnapshotContentName: contentName},
	}
	mustErrorIs(t, snapshotcoord.ValidateStaticBinding(forgedAttacker, contentAfterReject),
		snapshotcoord.ErrStaticBindingMismatch)

	boundVictim, err := coordinator.BindStatic(ctx, victimNamespace, victimName, contentName)
	mustNoErr(t, err)
	if boundVictim.Status.BoundVolumeSnapshotContentName != contentName {
		t.Fatalf("victim binding status = %q", boundVictim.Status.BoundVolumeSnapshotContentName)
	}
	if !boundVictim.Status.ReadyToUse {
		t.Fatal("legitimate victim binding should inherit ReadyToUse")
	}

	victimAfter, err := store.GetVolumeSnapshot(victimNamespace, victimName)
	mustNoErr(t, err)
	assertFinalizersExactly(t, victimAfter.Meta, snapshotcoord.FinalizerVolumeSnapshotBoundProtection)
	contentAfterBind, err := store.GetVolumeSnapshotContent(contentName)
	mustNoErr(t, err)
	assertFinalizersExactly(t, contentAfterBind.Meta, snapshotcoord.FinalizerVolumeSnapshotContentBoundProtection)

	cases := []struct {
		name   string
		mutate func(*snapshotcoord.VolumeSnapshot, *snapshotcoord.VolumeSnapshotContent)
	}{
		{
			name: "namespace mismatch",
			mutate: func(_ *snapshotcoord.VolumeSnapshot, content *snapshotcoord.VolumeSnapshotContent) {
				content.Spec.VolumeSnapshotRef.Namespace = "tenant-c"
			},
		},
		{
			name: "name mismatch",
			mutate: func(_ *snapshotcoord.VolumeSnapshot, content *snapshotcoord.VolumeSnapshotContent) {
				content.Spec.VolumeSnapshotRef.Name = "other-snapshot"
			},
		},
		{
			name: "UID mismatch",
			mutate: func(_ *snapshotcoord.VolumeSnapshot, content *snapshotcoord.VolumeSnapshotContent) {
				content.Spec.VolumeSnapshotRef.UID = "reused-name-wrong-uid"
			},
		},
		{
			name: "empty reverse UID",
			mutate: func(_ *snapshotcoord.VolumeSnapshot, content *snapshotcoord.VolumeSnapshotContent) {
				content.Spec.VolumeSnapshotRef.UID = ""
			},
		},
		{
			name: "snapshot status points elsewhere",
			mutate: func(snapshot *snapshotcoord.VolumeSnapshot, _ *snapshotcoord.VolumeSnapshotContent) {
				snapshot.Status.BoundVolumeSnapshotContentName = "other-content"
			},
		},
		{
			name: "snapshot source points elsewhere",
			mutate: func(snapshot *snapshotcoord.VolumeSnapshot, _ *snapshotcoord.VolumeSnapshotContent) {
				snapshot.Spec.Source.VolumeSnapshotContentName = "other-content"
			},
		},
	}
	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			caseSnapshot, err := store.GetVolumeSnapshot(victimNamespace, victimName)
			mustNoErr(t, err)
			caseContent, err := store.GetVolumeSnapshotContent(contentName)
			mustNoErr(t, err)
			tc.mutate(caseSnapshot, caseContent)
			mustErrorIs(t, snapshotcoord.ValidateStaticBinding(caseSnapshot, caseContent),
				snapshotcoord.ErrStaticBindingMismatch)
		})
	}

	rebindContent := &snapshotcoord.VolumeSnapshotContent{
		Meta: snapshotcoord.ObjectMeta{Name: "content-duplicate-takeover", UID: "content-duplicate-uid"},
		Spec: snapshotcoord.VolumeSnapshotContentSpec{
			Driver:         "fake.csi",
			DeletionPolicy: snapshotcoord.DeletionPolicyDelete,
			VolumeSnapshotRef: snapshotcoord.VolumeSnapshotRef{
				Namespace: victimNamespace,
				Name:      victimName,
				UID:       victimUID,
			},
			SourceHandle: "duplicate-physical-handle",
		},
		Status: snapshotcoord.VolumeSnapshotContentStatus{
			SnapshotHandle: "duplicate-physical-handle",
			ReadyToUse:     true,
		},
	}
	mustNoErr(t, store.PutVolumeSnapshotContent(rebindContent))
	_, err = coordinator.BindStatic(ctx, victimNamespace, victimName, rebindContent.Meta.Name)
	mustErrorIs(t, err, snapshotcoord.ErrStaticBindingMismatch)

	victimAfterRebind, err := store.GetVolumeSnapshot(victimNamespace, victimName)
	mustNoErr(t, err)
	if victimAfterRebind.Status.BoundVolumeSnapshotContentName != contentName {
		t.Fatalf("existing binding changed to %q", victimAfterRebind.Status.BoundVolumeSnapshotContentName)
	}
	rebindAfter, err := store.GetVolumeSnapshotContent(rebindContent.Meta.Name)
	mustNoErr(t, err)
	if rebindAfter.Meta.HasFinalizer(snapshotcoord.FinalizerVolumeSnapshotContentBoundProtection) {
		t.Fatal("duplicate takeover Content received bound finalizer")
	}

	createCalls, deleteCalls := driver.Counts()
	if createCalls != 0 || deleteCalls != 0 {
		t.Fatalf("security validation should not call CSI: create=%d delete=%d", createCalls, deleteCalls)
	}
}

func TestClonePVCRejectsSnapshotThatIsNotReady(t *testing.T) {
	ctx := context.Background()
	driver := newRecordingCSI(0)
	coordinator, store, _ := testCoordinator(t, driver)

	seedStaticPair(t, store, "ns", "pending-snapshot", "vs-pending", "content-pending",
		"handle-pending", snapshotcoord.DeletionPolicyDelete, false)
	_, err := coordinator.BindStatic(ctx, "ns", "pending-snapshot", "content-pending")
	mustNoErr(t, err)

	_, err = coordinator.CreateClonePVC(ctx, snapshotcoord.ClonePVCRequest{
		Namespace:    "ns",
		Name:         "blocked-clone",
		SnapshotName: "pending-snapshot",
	})
	mustErrorIs(t, err, snapshotcoord.ErrSnapshotNotReady)

	pvcs, err := store.ListPersistentVolumeClaims("ns")
	mustNoErr(t, err)
	if len(pvcs) != 0 {
		t.Fatalf("non-ready clone created %d PVCs", len(pvcs))
	}
	snapshot, err := store.GetVolumeSnapshot("ns", "pending-snapshot")
	mustNoErr(t, err)
	if snapshot.Meta.HasFinalizer(snapshotcoord.FinalizerVolumeSnapshotAsSourceProtection) {
		t.Fatal("as-source finalizer mounted before ReadyToUse")
	}

	snapshot.Status.ReadyToUse = true
	mustNoErr(t, store.PutVolumeSnapshot(snapshot))
	clone, err := coordinator.CreateClonePVC(ctx, snapshotcoord.ClonePVCRequest{
		Namespace:    "ns",
		Name:         "allowed-clone",
		SnapshotName: "pending-snapshot",
	})
	mustNoErr(t, err)
	if clone.Spec.DataSource == nil || clone.Spec.DataSource.Kind != snapshotcoord.KindVolumeSnapshot ||
		clone.Spec.DataSource.Name != "pending-snapshot" {
		t.Fatalf("clone data source incorrect: %+v", clone.Spec.DataSource)
	}
	updated, err := store.GetVolumeSnapshot("ns", "pending-snapshot")
	mustNoErr(t, err)
	if !updated.Meta.HasFinalizer(snapshotcoord.FinalizerVolumeSnapshotAsSourceProtection) {
		t.Fatal("successful clone did not mount as-source protection")
	}
}

func TestDeleteWaitsForCloneAndRemovesFinalizersInSafeOrder(t *testing.T) {
	ctx := context.Background()
	driver := newRecordingCSI(2)
	trail := newFinalizerTrail()
	coordinator, store, _ := testCoordinator(t, driver, snapshotcoord.WithFinalizerObserver(trail.observer))

	seedStaticPair(t, store, "ns", "protected-snapshot", "vs-protected", "content-protected",
		"handle-protected", snapshotcoord.DeletionPolicyDelete, true)
	_, err := coordinator.BindStatic(ctx, "ns", "protected-snapshot", "content-protected")
	mustNoErr(t, err)

	_, err = coordinator.CreateClonePVC(ctx, snapshotcoord.ClonePVCRequest{
		Namespace: "ns", Name: "clone-a", SnapshotName: "protected-snapshot",
	})
	mustNoErr(t, err)

	result, err := coordinator.DeleteSnapshot(ctx, "ns", "protected-snapshot")
	mustNoErr(t, err)
	if result.Phase != snapshotcoord.PhaseWaitingForClone {
		t.Fatalf("delete phase = %q, want %q", result.Phase, snapshotcoord.PhaseWaitingForClone)
	}
	if result.SnapshotDeleted || result.ContentDeleted {
		t.Fatal("snapshot/content terminated while clone reference existed")
	}

	snapshot, err := store.GetVolumeSnapshot("ns", "protected-snapshot")
	mustNoErr(t, err)
	if snapshot.Meta.DeletionTimestamp == nil {
		t.Fatal("snapshot missing DeletionTimestamp")
	}
	assertFinalizersExactly(t, snapshot.Meta,
		snapshotcoord.FinalizerVolumeSnapshotBoundProtection,
		snapshotcoord.FinalizerVolumeSnapshotAsSourceProtection)

	content, err := store.GetVolumeSnapshotContent("content-protected")
	mustNoErr(t, err)
	if content.Meta.DeletionTimestamp != nil {
		t.Fatal("Content deletion started before clone barrier cleared")
	}
	if _, deleteCalls := driver.Counts(); deleteCalls != 0 {
		t.Fatalf("CSI DeleteSnapshot called %d times while clone existed", deleteCalls)
	}

	_, err = coordinator.CreateClonePVC(ctx, snapshotcoord.ClonePVCRequest{
		Namespace: "ns", Name: "clone-b", SnapshotName: "protected-snapshot",
	})
	mustNoErr(t, err)

	waitingResult, err := coordinator.DeletePVC(ctx, "ns", "clone-a")
	mustNoErr(t, err)
	if waitingResult.Phase != snapshotcoord.PhaseWaitingForClone {
		t.Fatalf("after one clone removed phase = %q, want waiting", waitingResult.Phase)
	}
	if _, deleteCalls := driver.Counts(); deleteCalls != 0 {
		t.Fatalf("CSI cleanup started with clone-b remaining: %d calls", deleteCalls)
	}

	finalResult, err := coordinator.DeletePVC(ctx, "ns", "clone-b")
	mustNoErr(t, err)
	if !finalResult.SnapshotDeleted {
		t.Fatalf("final reconcile did not delete snapshot: %+v", finalResult)
	}
	if _, err := store.GetVolumeSnapshot("ns", "protected-snapshot"); !errors.Is(err, snapshotcoord.ErrNotFound) {
		t.Fatalf("snapshot still readable: %v", err)
	}
	if _, err := store.GetVolumeSnapshotContent("content-protected"); !errors.Is(err, snapshotcoord.ErrNotFound) {
		t.Fatalf("content still readable: %v", err)
	}
	_, deleteCalls := driver.Counts()
	if deleteCalls != 3 {
		t.Fatalf("DeleteSnapshot calls = %d, want 3 (two transient failures + success)", deleteCalls)
	}
	if !driver.WasDeleted("handle-protected") {
		t.Fatal("CSI handle was not successfully deleted")
	}

	wantRemovalOrder := []string{
		snapshotcoord.FinalizerVolumeSnapshotAsSourceProtection,
		snapshotcoord.FinalizerVolumeSnapshotContentBoundProtection,
		snapshotcoord.FinalizerVolumeSnapshotBoundProtection,
	}
	if got := trail.RemovalFinalizers(); !slices.Equal(got, wantRemovalOrder) {
		t.Fatalf("finalizer removal order = %v, want %v", got, wantRemovalOrder)
	}
}

func TestCSIDeleteRetriesUntilSuccessBeforeFinalizerRelease(t *testing.T) {
	ctx := context.Background()
	driver := newRecordingCSI(3)
	trail := newFinalizerTrail()
	coordinator, store, _ := testCoordinator(t, driver, snapshotcoord.WithFinalizerObserver(trail.observer))

	seedStaticPair(t, store, "ns", "retry-snapshot", "vs-retry", "content-retry",
		"handle-retry", snapshotcoord.DeletionPolicyDelete, true)
	_, err := coordinator.BindStatic(ctx, "ns", "retry-snapshot", "content-retry")
	mustNoErr(t, err)

	result, err := coordinator.DeleteSnapshot(ctx, "ns", "retry-snapshot")
	mustNoErr(t, err)
	if !result.SnapshotDeleted || !result.ContentDeleted {
		t.Fatalf("expected both objects deleted after CSI recovery: %+v", result)
	}
	_, deleteCalls := driver.Counts()
	if deleteCalls != 4 {
		t.Fatalf("CSI DeleteSnapshot calls = %d, want 4", deleteCalls)
	}
	if !driver.WasDeleted("handle-retry") {
		t.Fatal("final successful CSI deletion was not recorded")
	}

	wantOrder := []string{
		snapshotcoord.FinalizerVolumeSnapshotContentBoundProtection,
		snapshotcoord.FinalizerVolumeSnapshotBoundProtection,
	}
	if got := trail.RemovalFinalizers(); !slices.Equal(got, wantOrder) {
		t.Fatalf("removal order = %v, want %v", got, wantOrder)
	}
}

func TestRetainPolicyReleasesObjectsWithoutCSIDelete(t *testing.T) {
	ctx := context.Background()
	driver := newRecordingCSI(0)
	trail := newFinalizerTrail()
	coordinator, store, _ := testCoordinator(t, driver, snapshotcoord.WithFinalizerObserver(trail.observer))

	seedStaticPair(t, store, "ns", "retain-snapshot", "vs-retain", "content-retain",
		"physical-retained-handle", snapshotcoord.DeletionPolicyRetain, true)
	_, err := coordinator.BindStatic(ctx, "ns", "retain-snapshot", "content-retain")
	mustNoErr(t, err)

	result, err := coordinator.DeleteSnapshot(ctx, "ns", "retain-snapshot")
	mustNoErr(t, err)
	if !result.SnapshotDeleted || !result.ContentDeleted {
		t.Fatalf("Retain reconciliation should release objects: %+v", result)
	}
	_, deleteCalls := driver.Counts()
	if deleteCalls != 0 {
		t.Fatalf("Retain policy called CSI DeleteSnapshot %d times", deleteCalls)
	}
	if driver.WasDeleted("physical-retained-handle") {
		t.Fatal("Retain policy deleted the physical CSI snapshot")
	}
	wantOrder := []string{
		snapshotcoord.FinalizerVolumeSnapshotContentBoundProtection,
		snapshotcoord.FinalizerVolumeSnapshotBoundProtection,
	}
	if got := trail.RemovalFinalizers(); !slices.Equal(got, wantOrder) {
		t.Fatalf("removal order = %v, want %v", got, wantOrder)
	}
}

func TestConcurrentCloneAndDeleteProtection(t *testing.T) {
	ctx := context.Background()
	for iteration := 0; iteration < 20; iteration++ {
		t.Run(fmt.Sprintf("iteration-%02d", iteration), func(t *testing.T) {
			driver := newRecordingCSI(0)
			trail := newFinalizerTrail()
			coordinator, store, _ := testCoordinator(t, driver, snapshotcoord.WithFinalizerObserver(trail.observer))

			snapshotUID := fmt.Sprintf("vs-concurrent-%d", iteration)
			contentName := fmt.Sprintf("content-concurrent-%d", iteration)
			handle := fmt.Sprintf("handle-concurrent-%d", iteration)
			seedStaticPair(t, store, "ns", "snap", snapshotUID, contentName, handle,
				snapshotcoord.DeletionPolicyDelete, true)
			_, err := coordinator.BindStatic(ctx, "ns", "snap", contentName)
			mustNoErr(t, err)

			const cloneCount = 8
			start := make(chan struct{})
			var wg sync.WaitGroup
			cloneErrors := make(chan error, cloneCount)

			for cloneIndex := 0; cloneIndex < cloneCount; cloneIndex++ {
				pvcName := fmt.Sprintf("clone-%d-%d", iteration, cloneIndex)
				wg.Add(1)
				go func(name string) {
					defer wg.Done()
					<-start
					_, cloneErr := coordinator.CreateClonePVC(ctx, snapshotcoord.ClonePVCRequest{
						Namespace:    "ns",
						Name:         name,
						SnapshotName: "snap",
					})
					cloneErrors <- cloneErr
				}(pvcName)
			}

			var deleteResult *snapshotcoord.ReconcileResult
			var deleteErr error
			wg.Add(1)
			go func() {
				defer wg.Done()
				<-start
				deleteResult, deleteErr = coordinator.DeleteSnapshot(ctx, "ns", "snap")
			}()

			close(start)
			wg.Wait()
			close(cloneErrors)
			mustNoErr(t, deleteErr)

			for cloneErr := range cloneErrors {
				if cloneErr != nil && !errors.Is(cloneErr, snapshotcoord.ErrNotFound) {
					t.Fatalf("unexpected concurrent clone error: %v", cloneErr)
				}
			}

			pvcs, err := store.ListPersistentVolumeClaims("ns")
			mustNoErr(t, err)
			successfulClones := make([]string, 0, len(pvcs))
			for _, pvc := range pvcs {
				successfulClones = append(successfulClones, pvc.Meta.Name)
			}

			snapshot, snapshotErr := store.GetVolumeSnapshot("ns", "snap")
			if snapshotErr == nil {
				if snapshot.Meta.DeletionTimestamp == nil {
					t.Fatal("concurrent delete did not set DeletionTimestamp")
				}
				if len(pvcs) == 0 {
					t.Fatal("snapshot remains but no clone PVC references it")
				}
				if !snapshot.Meta.HasFinalizer(snapshotcoord.FinalizerVolumeSnapshotAsSourceProtection) {
					t.Fatal("active clone references did not retain as-source finalizer")
				}
				if deleteResult == nil || deleteResult.Phase != snapshotcoord.PhaseWaitingForClone {
					t.Fatalf("delete result = %+v, want WaitingForCloneProtection", deleteResult)
				}
				if _, deleteCalls := driver.Counts(); deleteCalls != 0 {
					t.Fatalf("CSI deletion raced ahead of clones: %d calls", deleteCalls)
				}
			} else {
				mustErrorIs(t, snapshotErr, snapshotcoord.ErrNotFound)
				if len(pvcs) != 0 {
					t.Fatalf("snapshot deleted but %d clone PVCs remain", len(pvcs))
				}
				if deleteResult == nil || !deleteResult.SnapshotDeleted {
					t.Fatalf("delete result = %+v, want deleted", deleteResult)
				}
				if _, deleteCalls := driver.Counts(); deleteCalls != 1 {
					t.Fatalf("CSI delete calls = %d, want 1", deleteCalls)
				}
			}

			for _, pvcName := range successfulClones {
				_, cleanupErr := coordinator.DeletePVC(ctx, "ns", pvcName)
				mustNoErr(t, cleanupErr)
			}

			if _, err := store.GetVolumeSnapshot("ns", "snap"); !errors.Is(err, snapshotcoord.ErrNotFound) {
				t.Fatalf("snapshot remained after clone cleanup: %v", err)
			}
			if _, err := store.GetVolumeSnapshotContent(contentName); !errors.Is(err, snapshotcoord.ErrNotFound) {
				t.Fatalf("content remained after clone cleanup: %v", err)
			}
			_, deleteCalls := driver.Counts()
			if deleteCalls != 1 {
				t.Fatalf("final CSI delete calls = %d, want exactly 1", deleteCalls)
			}
			if !driver.WasDeleted(handle) {
				t.Fatal("expected physical handle to be deleted after all clones removed")
			}

			removalOrder := trail.RemovalFinalizers()
			if len(successfulClones) > 0 {
				want := []string{
					snapshotcoord.FinalizerVolumeSnapshotAsSourceProtection,
					snapshotcoord.FinalizerVolumeSnapshotContentBoundProtection,
					snapshotcoord.FinalizerVolumeSnapshotBoundProtection,
				}
				if !slices.Equal(removalOrder, want) {
					t.Fatalf("concurrent removal order = %v, want %v", removalOrder, want)
				}
			} else {
				want := []string{
					snapshotcoord.FinalizerVolumeSnapshotContentBoundProtection,
					snapshotcoord.FinalizerVolumeSnapshotBoundProtection,
				}
				if !slices.Equal(removalOrder, want) {
					t.Fatalf("concurrent removal order = %v, want %v", removalOrder, want)
				}
			}
		})
	}
}

func TestDynamicSnapshotCreationAndIdempotentReconcile(t *testing.T) {
	ctx := context.Background()
	driver := newRecordingCSI(0)
	coordinator, store, _ := testCoordinator(t, driver, snapshotcoord.WithDriverName("fake.dynamic.csi"))

	sourcePVC := &snapshotcoord.PersistentVolumeClaim{
		Meta: snapshotcoord.ObjectMeta{Namespace: "ns", Name: "source-pvc", UID: "pvc-source-uid"},
	}
	mustNoErr(t, store.PutPersistentVolumeClaim(sourcePVC))
	snapshot := &snapshotcoord.VolumeSnapshot{
		Meta: snapshotcoord.ObjectMeta{Namespace: "ns", Name: "dynamic-snap", UID: "vs-dynamic-uid"},
		Spec: snapshotcoord.VolumeSnapshotSpec{
			Source: snapshotcoord.VolumeSnapshotSource{PersistentVolumeClaimName: "source-pvc"},
		},
	}
	mustNoErr(t, store.PutVolumeSnapshot(snapshot))

	first, err := coordinator.ReconcileSnapshot(ctx, "ns", "dynamic-snap")
	mustNoErr(t, err)
	if !first.Bound || !first.ReadyToUse || first.Phase != snapshotcoord.PhaseReady {
		t.Fatalf("unexpected first reconcile result: %+v", first)
	}
	createCalls, _ := driver.Counts()
	if createCalls != 1 {
		t.Fatalf("CreateSnapshot calls = %d, want 1", createCalls)
	}
	if len(driver.created) != 1 || driver.created[0].SourcePVCName != "source-pvc" ||
		driver.created[0].Namespace != "ns" || driver.created[0].VolumeSnapshotName != "dynamic-snap" {
		t.Fatalf("unexpected create request: %+v", driver.created)
	}

	boundSnapshot, err := store.GetVolumeSnapshot("ns", "dynamic-snap")
	mustNoErr(t, err)
	contentName := boundSnapshot.Status.BoundVolumeSnapshotContentName
	if contentName != "snapcontent-vs-dynamic-uid" {
		t.Fatalf("generated content name = %q", contentName)
	}
	content, err := store.GetVolumeSnapshotContent(contentName)
	mustNoErr(t, err)
	if !content.Spec.VolumeSnapshotRef.MatchesIdentity(boundSnapshot) {
		t.Fatalf("dynamic Content reverse ref %+v does not match Snapshot %s/%s UID %s",
			content.Spec.VolumeSnapshotRef, boundSnapshot.Meta.Namespace, boundSnapshot.Meta.Name, boundSnapshot.Meta.UID)
	}
	assertFinalizersExactly(t, boundSnapshot.Meta, snapshotcoord.FinalizerVolumeSnapshotBoundProtection)
	assertFinalizersExactly(t, content.Meta, snapshotcoord.FinalizerVolumeSnapshotContentBoundProtection)

	second, err := coordinator.ReconcileSnapshot(ctx, "ns", "dynamic-snap")
	mustNoErr(t, err)
	if second.Phase != snapshotcoord.PhaseReady || !second.Bound {
		t.Fatalf("unexpected second reconcile result: %+v", second)
	}
	createCalls, _ = driver.Counts()
	if createCalls != 1 {
		t.Fatalf("idempotent reconcile called CreateSnapshot %d times", createCalls)
	}
}

func TestCanceledCSIDeleteLeavesProtectionFinalizers(t *testing.T) {
	ctx, cancel := context.WithCancel(context.Background())
	driver := newRecordingCSI(0)
	driver.deleteAlways = errors.New("should not be called after canceled context")
	coordinator, store, _ := testCoordinator(t, driver)

	seedStaticPair(t, store, "ns", "cancel-snap", "vs-cancel", "content-cancel",
		"handle-cancel", snapshotcoord.DeletionPolicyDelete, true)
	_, err := coordinator.BindStatic(context.Background(), "ns", "cancel-snap", "content-cancel")
	mustNoErr(t, err)

	driver.deleteAlways = errors.New("CSI DeleteSnapshot permanently unavailable")
	done := make(chan error, 1)
	go func() {
		_, deleteErr := coordinator.DeleteSnapshot(ctx, "ns", "cancel-snap")
		done <- deleteErr
	}()
	time.Sleep(20 * time.Millisecond)
	cancel()

	select {
	case err := <-done:
		mustErrorIs(t, err, context.Canceled)
	case <-time.After(time.Second):
		t.Fatal("DeleteSnapshot did not return after context cancellation")
	}

	if _, deleteCalls := driver.Counts(); deleteCalls == 0 {
		t.Fatal("expected CSI retry attempts before cancellation")
	}

	snapshot, err := store.GetVolumeSnapshot("ns", "cancel-snap")
	mustNoErr(t, err)
	if snapshot.Meta.DeletionTimestamp == nil {
		t.Fatal("canceled deletion lost deletion timestamp")
	}
	if !snapshot.Meta.HasFinalizer(snapshotcoord.FinalizerVolumeSnapshotBoundProtection) {
		t.Fatal("VS bound finalizer was removed after canceled CSI cleanup")
	}
	content, err := store.GetVolumeSnapshotContent("content-cancel")
	mustNoErr(t, err)
	if !content.Meta.HasFinalizer(snapshotcoord.FinalizerVolumeSnapshotContentBoundProtection) {
		t.Fatal("VSC bound finalizer was removed after canceled CSI cleanup")
	}
}
