package snapshotter

import (
	"errors"
	"os"
	"path/filepath"
	"strings"
	"sync"
	"testing"
	"time"
)

func prepare(t *testing.T, s *Snapshotter, key, parent string, options ...Option) {
	t.Helper()
	if err := s.Prepare(key, parent, options...); err != nil {
		t.Fatalf("Prepare(%q, %q): %v", key, parent, err)
	}
}

func view(t *testing.T, s *Snapshotter, key, parent string, options ...Option) {
	t.Helper()
	if err := s.View(key, parent, options...); err != nil {
		t.Fatalf("View(%q, %q): %v", key, parent, err)
	}
}

func commit(t *testing.T, s *Snapshotter, name, key string) {
	t.Helper()
	if err := s.Commit(name, key); err != nil {
		t.Fatalf("Commit(%q, %q): %v", name, key, err)
	}
}

func writeLayer(t *testing.T, s *Snapshotter, key string, contents string) {
	t.Helper()
	path, err := s.LayerPath(key)
	if err != nil {
		t.Fatalf("LayerPath(%q): %v", key, err)
	}
	if err := os.MkdirAll(path, 0o755); err != nil {
		t.Fatalf("MkdirAll(%q): %v", path, err)
	}
	filename := filepath.Join(path, "layer.data")
	if err := os.WriteFile(filename, []byte(contents), 0o644); err != nil {
		t.Fatalf("WriteFile(%q): %v", filename, err)
	}
}

func TestDeepChainMountOrderAndIllegalTransitions(t *testing.T) {
	s := NewSnapshotter(t.TempDir())

	prepare(t, s, "base-build", "")
	commit(t, s, "base", "base-build")
	prepare(t, s, "layer1-build", "base")
	commit(t, s, "layer1", "layer1-build")
	prepare(t, s, "layer2-build", "layer1")
	commit(t, s, "layer2", "layer2-build")
	prepare(t, s, "container", "layer2")

	mounts, err := s.Mounts("container")
	if err != nil {
		t.Fatalf("Mounts: %v", err)
	}
	if len(mounts) != 1 {
		t.Fatalf("got %d mounts, want 1", len(mounts))
	}
	mount := mounts[0]
	if mount.Type != MountTypeOverlay {
		t.Fatalf("mount type = %q, want %q", mount.Type, MountTypeOverlay)
	}
	if mount.ReadOnly {
		t.Fatal("active mount must be writable")
	}

	layer2Path, _ := s.LayerPath("layer2")
	layer1Path, _ := s.LayerPath("layer1")
	basePath, _ := s.LayerPath("base")
	wantLower := []string{layer2Path, layer1Path, basePath}
	if len(mount.LowerDirs) != len(wantLower) {
		t.Fatalf("lowerdirs = %v, want %v", mount.LowerDirs, wantLower)
	}
	for i := range wantLower {
		if mount.LowerDirs[i] != wantLower[i] {
			t.Fatalf("lowerdirs = %v, want %v", mount.LowerDirs, wantLower)
		}
	}

	containerPath, _ := s.LayerPath("container")
	containerWork, _ := s.WorkPath("container")
	if mount.UpperDir != containerPath || mount.WorkDir != containerWork {
		t.Fatalf("upper/work = %q/%q, want %q/%q",
			mount.UpperDir, mount.WorkDir, containerPath, containerWork)
	}
	if got := mount.Options[0]; got != "lowerdir="+strings.Join(wantLower, ":") {
		t.Fatalf("lowerdir option = %q", got)
	}
	if got := mount.Options[1]; got != "upperdir="+containerPath {
		t.Fatalf("upperdir option = %q", got)
	}
	if got := mount.Options[2]; got != "workdir="+containerWork {
		t.Fatalf("workdir option = %q", got)
	}

	ancestors, err := s.Ancestors("container")
	if err != nil {
		t.Fatalf("Ancestors: %v", err)
	}
	if len(ancestors) != 3 || ancestors[0].Name != "layer2" ||
		ancestors[1].Name != "layer1" || ancestors[2].Name != "base" {
		t.Fatalf("ancestors = %+v", ancestors)
	}

	if _, err := s.Stat("base-build"); !errors.Is(err, ErrNotFound) {
		t.Fatalf("temporary key survived Commit: %v", err)
	}
	if _, err := s.Stat("layer2-build"); !errors.Is(err, ErrNotFound) {
		t.Fatalf("temporary key survived Commit: %v", err)
	}

	if err := s.Prepare("bad-active-parent", "container"); !errors.Is(err, ErrInvalidParent) {
		t.Fatalf("Prepare with Active parent error = %v, want ErrInvalidParent", err)
	}
	if err := s.View("bad-view-parent", "container"); !errors.Is(err, ErrInvalidParent) {
		t.Fatalf("View with Active parent error = %v, want ErrInvalidParent", err)
	}
	if err := s.Prepare("missing-parent", "does-not-exist"); !errors.Is(err, ErrParentNotFound) {
		t.Fatalf("missing parent error = %v, want ErrParentNotFound", err)
	}
	if err := s.Prepare("container", "layer2"); !errors.Is(err, ErrAlreadyExists) {
		t.Fatalf("duplicate key error = %v, want ErrAlreadyExists", err)
	}

	view(t, s, "readonly-view", "layer2")
	if err := s.Prepare("bad-view-parent", "readonly-view"); !errors.Is(err, ErrInvalidParent) {
		t.Fatalf("Prepare with View parent error = %v, want ErrInvalidParent", err)
	}
	if err := s.Commit("view-commit", "readonly-view"); !errors.Is(err, ErrInvalidState) {
		t.Fatalf("Commit(View) error = %v, want ErrInvalidState", err)
	}
	if err := s.Commit("layer2", "container"); !errors.Is(err, ErrAlreadyExists) {
		t.Fatalf("Commit duplicate name error = %v, want ErrAlreadyExists", err)
	}

	if err := s.Remove("layer2"); !errors.Is(err, ErrHasChildren) {
		t.Fatalf("Remove non-leaf error = %v, want ErrHasChildren", err)
	}
	if err := s.Remove("base"); !errors.Is(err, ErrHasChildren) {
		t.Fatalf("Remove base error = %v, want ErrHasChildren", err)
	}

	if err := s.Remove("container"); err != nil {
		t.Fatalf("Remove active leaf: %v", err)
	}
	if err := s.Remove("readonly-view"); err != nil {
		t.Fatalf("Remove view leaf: %v", err)
	}
	if err := s.Remove("layer2"); err != nil {
		t.Fatalf("Remove now-leaf committed: %v", err)
	}
	if err := s.Remove("layer2"); !errors.Is(err, ErrNotFound) {
		t.Fatalf("second Remove error = %v, want ErrNotFound", err)
	}
}

func TestViewSingleLayerDirectBindAndMultiLayerOverlay(t *testing.T) {
	s := NewSnapshotter(t.TempDir())
	prepare(t, s, "base-build", "")
	commit(t, s, "base", "base-build")
	prepare(t, s, "layer-build", "base")
	commit(t, s, "layer", "layer-build")

	view(t, s, "single-view", "base")
	single, err := s.Mounts("single-view")
	if err != nil {
		t.Fatalf("Mounts(single-view): %v", err)
	}
	if len(single) != 1 || single[0].Type != MountTypeBind {
		t.Fatalf("single-layer view mount = %+v, want one bind mount", single)
	}
	basePath, _ := s.LayerPath("base")
	if single[0].Source != basePath || !single[0].ReadOnly {
		t.Fatalf("single-layer view source/ro = %q/%t, want %q/true",
			single[0].Source, single[0].ReadOnly, basePath)
	}
	if !hasOption(single[0].Options, "bind") || !hasOption(single[0].Options, "ro") {
		t.Fatalf("single-layer view options = %v", single[0].Options)
	}

	view(t, s, "multi-view", "layer")
	multi, err := s.Mounts("multi-view")
	if err != nil {
		t.Fatalf("Mounts(multi-view): %v", err)
	}
	if len(multi) != 1 || multi[0].Type != MountTypeOverlay {
		t.Fatalf("multi-layer view mount = %+v, want overlay", multi)
	}
	layerPath, _ := s.LayerPath("layer")
	wantLower := []string{layerPath, basePath}
	if !equalStrings(multi[0].LowerDirs, wantLower) {
		t.Fatalf("multi-layer lowerdirs = %v, want %v", multi[0].LowerDirs, wantLower)
	}
	if !multi[0].ReadOnly || multi[0].UpperDir != "" || multi[0].WorkDir != "" {
		t.Fatalf("multi-layer view must be read-only without upper/work: %+v", multi[0])
	}
	if !hasOption(multi[0].Options, "lowerdir="+strings.Join(wantLower, ":")) ||
		!hasOption(multi[0].Options, "ro") {
		t.Fatalf("multi-layer view options = %v", multi[0].Options)
	}

	prepare(t, s, "active-one-parent", "base")
	active, err := s.Mounts("active-one-parent")
	if err != nil {
		t.Fatalf("Mounts(active-one-parent): %v", err)
	}
	if active[0].Type != MountTypeOverlay || active[0].UpperDir == "" || active[0].WorkDir == "" {
		t.Fatalf("single-parent active mount = %+v", active[0])
	}
	if !equalStrings(active[0].LowerDirs, []string{basePath}) {
		t.Fatalf("single-parent active lowerdirs = %v", active[0].LowerDirs)
	}

	view(t, s, "empty-view", "")
	empty, err := s.Mounts("empty-view")
	if err != nil {
		t.Fatalf("Mounts(empty-view): %v", err)
	}
	if empty[0].Type != MountTypeBind || !empty[0].ReadOnly {
		t.Fatalf("empty view mount = %+v", empty[0])
	}
}

func TestConcurrentCommitAndRemoveConflicts(t *testing.T) {
	t.Run("same active key", func(t *testing.T) {
		s := NewSnapshotter(t.TempDir())
		prepare(t, s, "temp", "")

		const workers = 24
		start := make(chan struct{})
		errs := make(chan error, workers)
		var wg sync.WaitGroup
		for i := 0; i < workers; i++ {
			wg.Add(1)
			go func() {
				defer wg.Done()
				<-start
				errs <- s.Commit("winner", "temp")
			}()
		}
		close(start)
		wg.Wait()
		close(errs)

		successes := 0
		for err := range errs {
			if err == nil {
				successes++
				continue
			}
			if !errors.Is(err, ErrNotFound) && !errors.Is(err, ErrInvalidState) &&
				!errors.Is(err, ErrAlreadyExists) {
				t.Fatalf("unexpected concurrent Commit error: %v", err)
			}
		}
		if successes != 1 {
			t.Fatalf("got %d successful commits, want exactly 1", successes)
		}
		if _, err := s.Stat("winner"); err != nil {
			t.Fatalf("winner not committed: %v", err)
		}
	})

	t.Run("same target name", func(t *testing.T) {
		s := NewSnapshotter(t.TempDir())
		const workers = 24
		for i := 0; i < workers; i++ {
			prepare(t, s, "temp-"+string(rune('a'+i)), "")
		}

		start := make(chan struct{})
		errs := make(chan error, workers)
		var wg sync.WaitGroup
		for i := 0; i < workers; i++ {
			key := "temp-" + string(rune('a'+i))
			wg.Add(1)
			go func() {
				defer wg.Done()
				<-start
				errs <- s.Commit("shared-name", key)
			}()
		}
		close(start)
		wg.Wait()
		close(errs)

		successes := 0
		for err := range errs {
			if err == nil {
				successes++
				continue
			}
			if !errors.Is(err, ErrAlreadyExists) {
				t.Fatalf("unexpected concurrent name collision error: %v", err)
			}
		}
		if successes != 1 {
			t.Fatalf("got %d successful commits, want exactly 1", successes)
		}
	})

	t.Run("commit versus remove", func(t *testing.T) {
		for i := 0; i < 50; i++ {
			s := NewSnapshotter(t.TempDir())
			prepare(t, s, "temp", "")
			start := make(chan struct{})
			errs := make(chan error, 2)
			var wg sync.WaitGroup
			wg.Add(2)
			go func() {
				defer wg.Done()
				<-start
				errs <- s.Commit("committed", "temp")
			}()
			go func() {
				defer wg.Done()
				<-start
				errs <- s.Remove("temp")
			}()
			close(start)
			wg.Wait()
			close(errs)

			successes := 0
			for err := range errs {
				if err == nil {
					successes++
				}
			}
			if successes != 1 {
				t.Fatalf("iteration %d: got %d successful operations, want exactly 1", i, successes)
			}
		}
	})

	t.Run("prepare child versus remove parent", func(t *testing.T) {
		for i := 0; i < 50; i++ {
			s := NewSnapshotter(t.TempDir())
			prepare(t, s, "base-temp", "")
			commit(t, s, "base", "base-temp")

			start := make(chan struct{})
			errs := make(chan error, 2)
			var wg sync.WaitGroup
			wg.Add(2)
			go func() {
				defer wg.Done()
				<-start
				errs <- s.Prepare("child", "base")
			}()
			go func() {
				defer wg.Done()
				<-start
				errs <- s.Remove("base")
			}()
			close(start)
			wg.Wait()
			close(errs)

			successes := 0
			for err := range errs {
				if err == nil {
					successes++
					continue
				}
				if !errors.Is(err, ErrHasChildren) && !errors.Is(err, ErrParentNotFound) {
					t.Fatalf("unexpected conflict error: %v", err)
				}
			}
			if successes != 1 {
				t.Fatalf("iteration %d: got %d successful operations, want exactly 1", i, successes)
			}
		}
	})
}

func TestLeaseExpiryCascadesAndRemovesInReverseTopology(t *testing.T) {
	s := NewSnapshotter(t.TempDir())
	now := time.Date(2026, 12, 5, 0, 0, 0, 0, time.UTC)
	if _, err := s.CreateLease("lease1", now.Add(time.Hour)); err != nil {
		t.Fatalf("CreateLease(lease1): %v", err)
	}
	if _, err := s.CreateLease("lease2", now.Add(2*time.Hour)); err != nil {
		t.Fatalf("CreateLease(lease2): %v", err)
	}

	prepare(t, s, "base-temp", "")
	writeLayer(t, s, "base-temp", "base-layer")
	commit(t, s, "base", "base-temp")

	prepare(t, s, "unique1-temp", "base")
	writeLayer(t, s, "unique1-temp", "unique-1")
	commit(t, s, "unique1", "unique1-temp")
	prepare(t, s, "container1", "unique1", WithLease("lease1"))

	prepare(t, s, "unique2-temp", "base")
	writeLayer(t, s, "unique2-temp", "unique-2")
	commit(t, s, "unique2", "unique2-temp")
	prepare(t, s, "container2", "unique2", WithLease("lease2"))

	if err := s.DeleteLease("lease1"); err != nil {
		t.Fatalf("DeleteLease(lease1): %v", err)
	}
	result, err := s.GC(now)
	if err != nil {
		t.Fatalf("GC after lease deletion: %v", err)
	}
	if !contains(result.Removed, "container1") || !contains(result.Removed, "unique1") {
		t.Fatalf("removed = %v, want container1 and unique1", result.Removed)
	}
	for _, protected := range []string{"base", "unique2", "container2"} {
		if !contains(result.Retained, protected) {
			t.Fatalf("retained = %v, missing %q", result.Retained, protected)
		}
	}
	if index(result.Removed, "container1") > index(result.Removed, "unique1") {
		t.Fatalf("removal order = %v, child must precede parent", result.Removed)
	}

	later := now.Add(3 * time.Hour)
	result, err = s.GC(later)
	if err != nil {
		t.Fatalf("GC after expiry: %v", err)
	}
	if !contains(result.ExpiredLeases, "lease2") {
		t.Fatalf("expired leases = %v, want lease2", result.ExpiredLeases)
	}
	wantOrder := []string{"container2", "unique2", "base"}
	if !equalStrings(result.Removed, wantOrder) {
		t.Fatalf("removed = %v, want reverse topological %v", result.Removed, wantOrder)
	}
	if len(result.Retained) != 0 {
		t.Fatalf("retained = %v, want empty", result.Retained)
	}
	if len(s.List()) != 0 {
		t.Fatalf("List after GC = %v, want empty", s.List())
	}
}

func TestDeletedLeaseDoesNotResurrectStaleAssociation(t *testing.T) {
	s := NewSnapshotter(t.TempDir())
	now := time.Date(2026, 12, 5, 0, 0, 0, 0, time.UTC)

	if _, err := s.CreateLease("lease", now.Add(time.Hour)); err != nil {
		t.Fatalf("CreateLease: %v", err)
	}
	prepare(t, s, "container", "", WithLease("lease"))
	if err := s.DeleteLease("lease"); err != nil {
		t.Fatalf("DeleteLease: %v", err)
	}

	// Reusing the same lease ID must not reattach snapshots from the deleted
	// lease generation.
	if _, err := s.CreateLease("lease", now.Add(2*time.Hour)); err != nil {
		t.Fatalf("recreate lease: %v", err)
	}

	result, err := s.GC(now)
	if err != nil {
		t.Fatalf("GC: %v", err)
	}
	if !contains(result.Removed, "container") {
		t.Fatalf("removed = %v, want stale container collected", result.Removed)
	}
}

func TestGCRefProtectsExplicitChain(t *testing.T) {
	s := NewSnapshotter(t.TempDir())
	now := time.Date(2026, 12, 5, 0, 0, 0, 0, time.UTC)

	prepare(t, s, "base-temp", "")
	writeLayer(t, s, "base-temp", "base-layer")
	commit(t, s, "base", "base-temp")
	prepare(t, s, "layer-temp", "base")
	commit(t, s, "layer", "layer-temp")
	prepare(t, s, "container", "layer")

	if _, err := s.CreateLeaseWithLabels("pin", time.Time{}, map[string]string{
		LabelGCRef: "base",
	}); err != nil {
		t.Fatalf("CreateLeaseWithLabels: %v", err)
	}

	result, err := s.GC(now)
	if err != nil {
		t.Fatalf("GC: %v", err)
	}
	if !contains(result.Retained, "base") {
		t.Fatalf("retained = %v, gc.ref must protect base", result.Retained)
	}
	if !contains(result.Removed, "container") || !contains(result.Removed, "layer") {
		t.Fatalf("removed = %v, want container and layer", result.Removed)
	}

	if err := s.DeleteLease("pin"); err != nil {
		t.Fatalf("DeleteLease: %v", err)
	}
	result, err = s.GC(now)
	if err != nil {
		t.Fatalf("GC after unpin: %v", err)
	}
	if !contains(result.Removed, "base") {
		t.Fatalf("removed = %v, want base after explicit pin removed", result.Removed)
	}

	// A gc.ref label attached directly to a snapshot is also an explicit
	// pin, independent of whether its holder itself remains reachable.
	prepare(t, s, "base2-temp", "")
	commit(t, s, "base2", "base2-temp")
	view(t, s, "marker", "base2", WithLabel(LabelGCRef, "base2"))

	result, err = s.GC(now)
	if err != nil {
		t.Fatalf("GC with snapshot gc.ref: %v", err)
	}
	if !contains(result.Removed, "marker") || !contains(result.Retained, "base2") {
		t.Fatalf("snapshot gc.ref result = removed %v retained %v",
			result.Removed, result.Retained)
	}

	result, err = s.GC(now)
	if err != nil {
		t.Fatalf("GC after holder removal: %v", err)
	}
	if !contains(result.Removed, "base2") {
		t.Fatalf("base2 should be collected once its gc.ref holder is gone: removed %v",
			result.Removed)
	}
}

func TestExclusiveAndSharedLayerUsage(t *testing.T) {
	s := NewSnapshotter(t.TempDir())

	prepare(t, s, "base-build", "")
	writeLayer(t, s, "base-build", strings.Repeat("b", 10))
	commit(t, s, "base", "base-build")

	prepare(t, s, "layer-build", "base")
	writeLayer(t, s, "layer-build", strings.Repeat("l", 20))
	commit(t, s, "layer", "layer-build")

	prepare(t, s, "container1", "layer")
	writeLayer(t, s, "container1", strings.Repeat("1", 5))
	prepare(t, s, "container2", "layer")
	writeLayer(t, s, "container2", strings.Repeat("2", 7))

	report, err := s.Usage()
	if err != nil {
		t.Fatalf("Usage: %v", err)
	}
	if got := report.Layers["base"]; got.Size != 10 || got.RefCount != 2 ||
		got.Exclusive != 0 || got.Shared != 10 {
		t.Fatalf("base usage = %+v", got)
	}
	if got := report.Layers["layer"]; got.Size != 20 || got.RefCount != 2 ||
		got.Exclusive != 0 || got.Shared != 20 {
		t.Fatalf("layer usage = %+v", got)
	}
	if got := report.Layers["container1"]; got.Size != 5 || got.RefCount != 1 ||
		got.Exclusive != 5 || got.Shared != 0 {
		t.Fatalf("container1 usage = %+v", got)
	}
	if got := report.Layers["container2"]; got.Size != 7 || got.RefCount != 1 ||
		got.Exclusive != 7 || got.Shared != 0 {
		t.Fatalf("container2 usage = %+v", got)
	}
	if report.TotalSize != 42 || report.TotalExclusive != 12 ||
		report.TotalShared != 30 || report.SharedLayers != 2 {
		t.Fatalf("totals = size %d exclusive %d shared %d sharedLayers %d",
			report.TotalSize, report.TotalExclusive, report.TotalShared, report.SharedLayers)
	}
	if got := report.Roots["container1"]; got.Size != 35 || got.Exclusive != 5 || got.Shared != 30 {
		t.Fatalf("container1 root usage = %+v", got)
	}

	if err := s.Remove("container1"); err != nil {
		t.Fatalf("Remove(container1): %v", err)
	}
	report, err = s.Usage()
	if err != nil {
		t.Fatalf("Usage after Remove: %v", err)
	}
	if got := report.Layers["base"]; got.RefCount != 1 || got.Exclusive != 10 || got.Shared != 0 {
		t.Fatalf("base usage after Remove = %+v", got)
	}
	if report.TotalSize != 37 || report.TotalExclusive != 37 ||
		report.TotalShared != 0 || report.SharedLayers != 0 {
		t.Fatalf("totals after Remove = %+v", report)
	}

	if size, err := s.DiskUsage("container2"); err != nil || size != 7 {
		t.Fatalf("DiskUsage(container2) = %d, %v", size, err)
	}
}

func hasOption(options []string, target string) bool {
	for _, option := range options {
		if option == target {
			return true
		}
	}
	return false
}

func equalStrings(left, right []string) bool {
	if len(left) != len(right) {
		return false
	}
	for i := range left {
		if left[i] != right[i] {
			return false
		}
	}
	return true
}

func contains(items []string, target string) bool {
	return index(items, target) >= 0
}

func index(items []string, target string) int {
	for i, item := range items {
		if item == target {
			return i
		}
	}
	return -1
}
