package zab_test

import (
	"errors"
	"testing"

	"prescreen.local/ps-e5ab9148e8/zab"
)

func TestLogCommitReplayAndTruncateGuard(t *testing.T) {
	entry1 := testEntry(1, 1, "one")
	entry2 := testEntry(1, 2, "two")
	log, err := zab.NewLogFromEntries([]zab.Entry{entry1, entry2}, zxid(1, 2))
	if err != nil {
		t.Fatal(err)
	}

	if err := log.CommitThrough(zxid(1, 1)); err != nil {
		t.Fatalf("replaying older COMMIT should be idempotent: %v", err)
	}
	if log.CommittedThrough() != zxid(1, 2) {
		t.Fatalf("commit boundary moved backwards to %s", log.CommittedThrough())
	}

	removed, err := log.Truncate(zxid(1, 2))
	if err != nil {
		t.Fatalf("Truncate at committed boundary: %v", err)
	}
	if len(removed) != 0 || log.Len() != 2 {
		t.Fatalf("boundary truncation removed %d entries; len=%d", len(removed), log.Len())
	}

	if _, err := log.Truncate(zxid(1, 1)); !errors.Is(err, zab.ErrTruncateCommitted) {
		t.Fatalf("Truncate below committed prefix error = %v, want ErrTruncateCommitted", err)
	}
}

func TestSyncPlannerPlanAllAndSort(t *testing.T) {
	entry1 := testEntry(1, 1, "one")
	entry2 := testEntry(1, 2, "two")
	planner := zab.NewSyncPlanner(mustHistory(t, entry1, entry2))

	plans, err := planner.PlanAll(
		zab.PeerState{
			ID:               "lagging",
			LastZXID:         zxid(1, 1),
			CommittedThrough: zxid(1, 1),
			Entries:          []zab.Entry{entry1},
		},
		zab.PeerStateFromLog("current", func() *zab.Log {
			log, err := zab.NewLogFromEntries([]zab.Entry{entry1, entry2}, zxid(1, 2))
			if err != nil {
				t.Fatal(err)
			}
			return log
		}()),
	)
	if err != nil {
		t.Fatalf("PlanAll: %v", err)
	}
	if len(plans) != 2 {
		t.Fatalf("plans length = %d", len(plans))
	}
	zab.SortPlansByPeer(plans)
	if plans[0].PeerID != "current" || plans[1].PeerID != "lagging" {
		t.Fatalf("sorted peer order = %q, %q", plans[0].PeerID, plans[1].PeerID)
	}
	if !plans[0].UpToDate {
		t.Fatal("current peer should be up-to-date")
	}
	requireOperations(t, plans[1], zab.DIFF)
}

func TestLeaderRejectsExplicitCommittedBoundaryAboveMax(t *testing.T) {
	planner := zab.NewSyncPlanner(mustHistory(t, testEntry(1, 1, "one")))
	_, err := planner.Plan(zab.PeerState{
		ID:               "unsafe",
		LastZXID:         zxid(1, 9),
		CommittedThrough: zxid(1, 9),
	})
	if !errors.Is(err, zab.ErrCommittedDivergence) {
		t.Fatalf("Plan error = %v, want ErrCommittedDivergence", err)
	}
}
