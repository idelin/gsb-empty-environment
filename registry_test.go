package dynamicfilter

import (
	"fmt"
	"sync"
	"testing"
	"time"
)

func intKeyDomain(values ...int64) TupleDomain {
	out := make([]Value, len(values))
	for i, value := range values {
		out[i] = Int64(value)
	}
	return TupleDomain{"k": Discrete(KindInt64, out...)}
}

func TestBuildBarrierPreventsPrematurePruning(t *testing.T) {
	registry := NewDynamicFilterRegistry()
	if err := registry.Register("join", 2, WithKeys("k")); err != nil {
		t.Fatal(err)
	}
	if err := registry.Report("join", "p1", intKeyDomain(1)); err != nil {
		t.Fatal(err)
	}

	pending, err := registry.Snapshot("join")
	if err != nil {
		t.Fatal(err)
	}
	if pending.Complete || pending.Received != 1 || pending.Expected != 2 {
		t.Fatalf("unexpected pending snapshot: %+v", pending)
	}
	splitForP2 := SplitStats{Columns: map[string]ColumnStats{
		"k": NewColumnStats(Int64(100), Int64(100), 0, 1),
	}}
	if decision, err := registry.Prune("join", splitForP2); err != nil {
		t.Fatal(err)
	} else if decision.Prune {
		t.Fatalf("must not prune before all build partitions report: %+v", decision)
	}

	if err := registry.Report("join", "p2", intKeyDomain(100)); err != nil {
		t.Fatal(err)
	}
	ready, err := registry.Snapshot("join")
	if err != nil {
		t.Fatal(err)
	}
	if !ready.Complete || ready.Received != 2 {
		t.Fatalf("barrier did not complete: %+v", ready)
	}
	if decision := ready.PruneSplit(splitForP2); decision.Prune {
		t.Fatalf("union must retain the p2 key: %+v", decision)
	}
	splitForNeither := SplitStats{Columns: map[string]ColumnStats{
		"k": NewColumnStats(Int64(50), Int64(60), 0, 1),
	}}
	if decision := ready.PruneSplit(splitForNeither); !decision.Prune {
		t.Fatalf("completed union should prune a disjoint split: %+v", decision)
	}
}

func TestDuplicatePartitionBeforeBarrierReplacesReport(t *testing.T) {
	registry := NewRegistry()
	if err := registry.Register("join", 2, WithKeys("k")); err != nil {
		t.Fatal(err)
	}
	if err := registry.Report("join", "p1", intKeyDomain(1)); err != nil {
		t.Fatal(err)
	}
	if err := registry.Report("join", "p1", intKeyDomain(2)); err != nil {
		t.Fatal(err)
	}
	if snapshot, err := registry.Snapshot("join"); err != nil {
		t.Fatal(err)
	} else if snapshot.Complete || snapshot.Received != 1 {
		t.Fatalf("duplicate partition must replace, not complete: %+v", snapshot)
	}
	if err := registry.Report("join", "p2", intKeyDomain(3)); err != nil {
		t.Fatal(err)
	}
	if err := registry.Report("join", "p1", intKeyDomain(4)); err == nil {
		t.Fatal("reports after the barrier must be rejected")
	}
}

func TestEmptyBuildShortCircuitsAllSplits(t *testing.T) {
	registry := NewRegistry()
	if err := registry.Register("no-partitions-no-keys", 0); err != nil {
		t.Fatal(err)
	}
	if snapshot, err := registry.Snapshot("no-partitions-no-keys"); err != nil {
		t.Fatal(err)
	} else if !snapshot.Complete || !snapshot.NoMatches || !snapshot.PruneSplit(SplitStats{}).Prune {
		t.Fatalf("zero partitions must immediately prune everything: %+v", snapshot)
	}

	if err := registry.Register("zero-partitions", 0, WithKeys("k")); err != nil {
		t.Fatal(err)
	}
	snapshot, err := registry.WaitTimeout("zero-partitions", 0)
	if err != nil {
		t.Fatal(err)
	}
	if !snapshot.Complete || !snapshot.NoMatches {
		t.Fatalf("zero-partition build must be immediately complete: %+v", snapshot)
	}
	if decision := snapshot.PruneSplit(SplitStats{}); !decision.Prune {
		t.Fatalf("empty build must prune without stats: %+v", decision)
	}

	if err := registry.Register("empty-reports", 2, WithKeys("k")); err != nil {
		t.Fatal(err)
	}
	empty, err := BuildTupleDomain([]string{"k"}, nil, BuildOptions{MaxSizeBytes: 1})
	if err != nil {
		t.Fatal(err)
	}
	if !empty.IsNone() {
		t.Fatalf("empty report helper must be NONE even under a byte budget: %s", empty)
	}
	if err := registry.Report("empty-reports", "p1", empty); err != nil {
		t.Fatal(err)
	}
	if err := registry.Report("empty-reports", "p2", empty); err != nil {
		t.Fatal(err)
	}
	snapshot, err = registry.Snapshot("empty-reports")
	if err != nil {
		t.Fatal(err)
	}
	if !snapshot.Complete || !snapshot.NoMatches {
		t.Fatalf("empty build reports must become a NONE filter: %+v", snapshot)
	}

	if err := registry.Register("empty-map-report", 1, WithKeys("k")); err != nil {
		t.Fatal(err)
	}
	if err := registry.Report("empty-map-report", "p1", TupleDomain{}); err != nil {
		t.Fatal(err)
	}
	if snapshot, err := registry.Snapshot("empty-map-report"); err != nil {
		t.Fatal(err)
	} else if !snapshot.NoMatches {
		t.Fatalf("empty TupleDomain report must represent an empty build partition: %+v", snapshot)
	}
}

func TestRegistryWideningAndFallbackLoseNoKeys(t *testing.T) {
	values := []int64{10, 20, 30, 40, 50}
	domains := intKeyDomain(values...)

	widened := NewRegistry()
	if err := widened.Register("widened", 1,
		WithKeys("k"),
		WithMaxDistinctValues(2),
		WithMaxSizeBytes(1<<20),
	); err != nil {
		t.Fatal(err)
	}
	if err := widened.Report("widened", "p1", domains); err != nil {
		t.Fatal(err)
	}
	snapshot, err := widened.Snapshot("widened")
	if err != nil {
		t.Fatal(err)
	}
	if snapshot.Domains["k"].Kind() != DomainRanges {
		t.Fatalf("expected compacted range domain, got %s", snapshot.Domains["k"])
	}
	for _, value := range values {
		stats := SplitStats{Columns: map[string]ColumnStats{
			"k": NewColumnStats(Int64(value), Int64(value), 0, 1),
		}}
		if decision := snapshot.PruneSplit(stats); decision.Prune {
			t.Fatalf("compaction lost build key %d: %+v", value, decision)
		}
	}

	fallback := NewRegistry()
	if err := fallback.Register("fallback", 1,
		WithKeys("k"),
		WithMaxDistinctValues(2),
		WithMaxSizeBytes(1),
	); err != nil {
		t.Fatal(err)
	}
	if err := fallback.Report("fallback", "p1", domains); err != nil {
		t.Fatal(err)
	}
	snapshot, err = fallback.Snapshot("fallback")
	if err != nil {
		t.Fatal(err)
	}
	if !snapshot.Domains["k"].IsAll() {
		t.Fatalf("byte budget overflow must fall back to ALL, got %s", snapshot.Domains["k"])
	}
	if decision := snapshot.PruneSplit(SplitStats{Columns: map[string]ColumnStats{
		"k": NewColumnStats(Int64(999), Int64(1000), 0, 1),
	}}); decision.Prune {
		t.Fatalf("ALL fallback must not prune: %+v", decision)
	}
}

func TestEqualityExcludesNullButNullSafeRetainsIt(t *testing.T) {
	nullStats := SplitStats{Columns: map[string]ColumnStats{
		"k": {NullCount: 10, HasNullCount: true, RowCount: 10, HasRowCount: true},
	}}
	build := TupleDomain{"k": Discrete(KindInt64, Int64(1), Null())}

	equality := NewRegistry()
	if err := equality.Register("eq", 1, WithKeys("k")); err != nil {
		t.Fatal(err)
	}
	if err := equality.Report("eq", "p1", build); err != nil {
		t.Fatal(err)
	}
	equalitySnapshot, err := equality.Snapshot("eq")
	if err != nil {
		t.Fatal(err)
	}
	if equalitySnapshot.Domains["k"].AllowsNull() {
		t.Fatalf("ordinary equality filter retained NULL: %s", equalitySnapshot.Domains["k"])
	}
	if decision := equalitySnapshot.PruneSplit(nullStats); !decision.Prune {
		t.Fatalf("ordinary equality should prune a NULL-only split: %+v", decision)
	}

	nullSafe := NewRegistry()
	if err := nullSafe.Register("ns", 1, WithKeys("k"), WithNullSafe(true)); err != nil {
		t.Fatal(err)
	}
	if err := nullSafe.Report("ns", "p1", build); err != nil {
		t.Fatal(err)
	}
	nullSafeSnapshot, err := nullSafe.Snapshot("ns")
	if err != nil {
		t.Fatal(err)
	}
	if !nullSafeSnapshot.Domains["k"].AllowsNull() {
		t.Fatalf("NULL-safe filter dropped NULL: %s", nullSafeSnapshot.Domains["k"])
	}
	if decision := nullSafeSnapshot.PruneSplit(nullStats); decision.Prune {
		t.Fatalf("NULL-safe filter must retain NULL-only splits: %+v", decision)
	}
}

func TestWaitTimeoutReleasesScanAndLateFilterStillApplies(t *testing.T) {
	registry := NewRegistry()
	if err := registry.Register("late", 1, WithKeys("k"), WithWaitTimeout(5*time.Millisecond)); err != nil {
		t.Fatal(err)
	}
	scan, err := registry.ScanFilter("late")
	if err != nil {
		t.Fatal(err)
	}

	released := make(chan Snapshot, 1)
	go func() {
		released <- scan.WaitDefault()
	}()
	select {
	case snapshot := <-released:
		if snapshot.Complete {
			t.Fatalf("build unexpectedly complete before report: %+v", snapshot)
		}
	case <-time.After(2 * time.Second):
		t.Fatal("probe wait deadlocked past dynamicFilteringWaitTimeout")
	}

	disjoint := SplitStats{Columns: map[string]ColumnStats{
		"k": NewColumnStats(Int64(7), Int64(7), 0, 1),
	}}
	if decision := scan.Prune(disjoint); decision.Prune {
		t.Fatalf("timed-out pending filter must scan unfiltered: %+v", decision)
	}

	if err := registry.Report("late", "p1", intKeyDomain(7)); err != nil {
		t.Fatal(err)
	}
	if snapshot := scan.WaitDefault(); !snapshot.Complete {
		t.Fatalf("late build did not activate: %+v", snapshot)
	}
	if decision := scan.Prune(disjoint); decision.Prune {
		t.Fatalf("late filter must not prune a matching remaining split: %+v", decision)
	}
	if decision := scan.Prune(SplitStats{Columns: map[string]ColumnStats{
		"k": NewColumnStats(Int64(8), Int64(9), 0, 1),
	}}); !decision.Prune {
		t.Fatalf("late filter must prune non-matching remaining splits: %+v", decision)
	}
}

func TestMultipleFiltersIntersectForPruning(t *testing.T) {
	registry := NewRegistry()
	if err := registry.Register("first", 1, WithKeys("k")); err != nil {
		t.Fatal(err)
	}
	if err := registry.Register("second", 1, WithKeys("k")); err != nil {
		t.Fatal(err)
	}
	if err := registry.Register("pending", 1, WithKeys("k")); err != nil {
		t.Fatal(err)
	}
	if err := registry.Report("first", "p1", intKeyDomain(1, 2, 3, 4, 5, 6, 7, 8)); err != nil {
		t.Fatal(err)
	}
	if err := registry.Report("second", "p1", intKeyDomain(5, 6, 7, 8, 9, 10)); err != nil {
		t.Fatal(err)
	}

	ids := []string{"first", "second", "pending"}
	low := SplitStats{Columns: map[string]ColumnStats{
		"k": NewColumnStats(Int64(1), Int64(2), 0, 1),
	}}
	if decision, err := registry.PruneMany(ids, low); err != nil {
		t.Fatal(err)
	} else if !decision.Prune {
		t.Fatalf("intersection should prune values outside the second filter: %+v", decision)
	}
	high := SplitStats{Columns: map[string]ColumnStats{
		"k": NewColumnStats(Int64(9), Int64(10), 0, 1),
	}}
	if decision, err := registry.PruneMany(ids, high); err != nil {
		t.Fatal(err)
	} else if !decision.Prune {
		t.Fatalf("intersection should prune values outside the first filter: %+v", decision)
	}
	inside := SplitStats{Columns: map[string]ColumnStats{
		"k": NewColumnStats(Int64(5), Int64(6), 0, 1),
	}}
	if decision, err := registry.PruneMany(ids, inside); err != nil {
		t.Fatal(err)
	} else if decision.Prune {
		t.Fatalf("value inside both filters must survive: %+v", decision)
	}

	if err := registry.Register("narrow-a", 1, WithKeys("k")); err != nil {
		t.Fatal(err)
	}
	if err := registry.Register("narrow-b", 1, WithKeys("k")); err != nil {
		t.Fatal(err)
	}
	if err := registry.Report("narrow-a", "p1", intKeyDomain(4)); err != nil {
		t.Fatal(err)
	}
	if err := registry.Report("narrow-b", "p1", intKeyDomain(6)); err != nil {
		t.Fatal(err)
	}
	wideStats := SplitStats{Columns: map[string]ColumnStats{
		"k": NewColumnStats(Int64(0), Int64(10), 0, 1),
	}}
	if decision, err := registry.PruneMany([]string{"narrow-a", "narrow-b"}, wideStats); err != nil {
		t.Fatal(err)
	} else if !decision.Prune {
		t.Fatalf("empty intersection of otherwise-overlapping filters must prune: %+v", decision)
	}
}

func TestConcurrentReportsAndPrunes(t *testing.T) {
	const partitions = 64
	registry := NewRegistry()
	if err := registry.Register("race", partitions, WithKeys("k")); err != nil {
		t.Fatal(err)
	}

	start := make(chan struct{})
	stopReaders := make(chan struct{})
	errCh := make(chan error, partitions+8)
	var reporters sync.WaitGroup
	for i := 0; i < partitions; i++ {
		reporters.Add(1)
		go func(i int) {
			defer reporters.Done()
			<-start
			if err := registry.Report("race", fmt.Sprintf("p-%02d", i), intKeyDomain(int64(i))); err != nil {
				errCh <- err
			}
		}(i)
	}

	var readers sync.WaitGroup
	for i := 0; i < 8; i++ {
		readers.Add(1)
		go func() {
			defer readers.Done()
			<-start
			for {
				select {
				case <-stopReaders:
					return
				default:
					snapshot, err := registry.WaitTimeout("race", 0)
					if err != nil {
						errCh <- err
						return
					}
					_ = snapshot.PruneSplit(SplitStats{Columns: map[string]ColumnStats{
						"k": NewColumnStats(Int64(1000), Int64(1001), 0, 10),
					}})
				}
			}
		}()
	}

	close(start)
	reporters.Wait()
	close(stopReaders)
	readers.Wait()
	close(errCh)
	for err := range errCh {
		t.Fatal(err)
	}

	snapshot, err := registry.Snapshot("race")
	if err != nil {
		t.Fatal(err)
	}
	if !snapshot.Complete || snapshot.Received != partitions {
		t.Fatalf("concurrent barrier did not complete: %+v", snapshot)
	}
	if decision := snapshot.PruneSplit(SplitStats{Columns: map[string]ColumnStats{
		"k": NewColumnStats(Int64(1000), Int64(1001), 0, 10),
	}}); !decision.Prune {
		t.Fatalf("completed concurrent filter should prune disjoint split: %+v", decision)
	}
	for _, value := range []int64{0, 31, 63} {
		if !snapshot.Domains["k"].Contains(Int64(value)) {
			t.Fatalf("concurrent union lost build key %d", value)
		}
	}
}
