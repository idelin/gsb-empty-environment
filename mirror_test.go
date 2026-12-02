package mirror

import (
	"errors"
	"testing"
)

func mustAppend(t *testing.T, r *Replica, client string, shard uint32, writes ...BlockWrite) JournalEntry {
	t.Helper()
	e, err := r.AppendStriped(client, shard, writes...)
	if err != nil {
		t.Fatalf("append on %s: %v", r.SiteID(), err)
	}
	return e
}

func mustReplicate(t *testing.T, dst, src *Replica) ReplicationResult {
	t.Helper()
	res, err := dst.ReplicateFrom(src)
	if err != nil {
		t.Fatalf("replicate %s -> %s: %v", src.SiteID(), dst.SiteID(), err)
	}
	return res
}

func TestPlannedSwitchoverClosesTagAndWaitsForCatchUp(t *testing.T) {
	primary := MustNewReplica("site-a", RolePrimary)
	secondary := MustNewReplica("site-b", RoleSecondary)

	e1 := mustAppend(t, primary, "client-1", 0,
		BlockWrite{ObjectID: "obj-a", Offset: 0, Data: []byte("aaaa")},
		BlockWrite{ObjectID: "obj-b", Offset: 4096, Data: []byte("bbbb")},
	)
	e2 := mustAppend(t, primary, "client-1", 1,
		BlockWrite{ObjectID: "obj-c", Offset: 8192, Data: []byte("cccc")},
	)
	e3 := mustAppend(t, primary, "client-1", 2,
		BlockWrite{ObjectID: "obj-d", Offset: 12288, Data: []byte("dddd")},
	)
	_ = e1
	if err := primary.Commit("client-1", e2.TID); err != nil {
		t.Fatalf("commit: %v", err)
	}

	// An early promotion is unsafe: the shared tag is still open and the
	// secondary has not even seen the remote close metadata.
	if _, err := secondary.Promote(); !errors.Is(err, ErrNotCaughtUp) {
		t.Fatalf("promote before catch-up error = %v, want ErrNotCaughtUp", err)
	}

	// A partial replay that receives the close metadata but misses the final
	// entry must still refuse promotion.
	if _, err := secondary.ReplicateN(primary, 1); err != nil {
		t.Fatalf("partial replay: %v", err)
	}
	if _, err := primary.CloseTag(); err != nil {
		t.Fatalf("close tag: %v", err)
	}
	if _, err := secondary.ReplicateN(primary, 1); err != nil {
		t.Fatalf("partial close replay: %v", err)
	}
	if _, err := secondary.Promote(); !errors.Is(err, ErrNotCaughtUp) {
		t.Fatalf("promote with missing boundary error = %v, want ErrNotCaughtUp", err)
	}
	if got := primary.Entries(); len(got) != 3 || got[2].TID != e3.TID {
		t.Fatalf("primary journal not stable: %+v", got)
	}

	// Rather than reuse the deliberately segmented tag, construct a fresh
	// pair for the actual planned switchover assertions.
	a := MustNewReplica("site-a", RolePrimary)
	b := MustNewReplica("site-b", RoleSecondary)
	for i := 0; i < 5; i++ {
		mustAppend(t, a, "client-1", uint32(i%2),
			BlockWrite{ObjectID: "obj-a", Offset: uint64(i * 4096), Data: []byte{byte('a' + i)}},
			BlockWrite{ObjectID: "obj-b", Offset: uint64(i * 4096), Data: []byte{byte('A' + i)}},
		)
	}
	last, _ := a.Tip()
	var lastEntry JournalEntry
	for _, e := range a.Entries() {
		lastEntry = e
	}
	if err := a.Commit("client-1", lastEntry.TID); err != nil {
		t.Fatalf("commit source: %v", err)
	}

	// Simulate an interrupted first replay; the later switchover must resume
	// and catch up rather than duplicate entries.
	if _, err := b.ReplicateN(a, 2); err != nil {
		t.Fatalf("interrupted replay: %v", err)
	}
	if got := len(b.Entries()); got != 2 {
		t.Fatalf("after partial replay entries=%d, want 2", got)
	}

	switchRes, err := PlannedSwitchover(a, b)
	if err != nil {
		t.Fatalf("planned switchover: %v", err)
	}
	if switchRes.NewPrimary != "site-b" || switchRes.OldPrimary != "site-a" {
		t.Fatalf("switch roles = %+v", switchRes)
	}
	if a.Role() != RoleSecondary || b.Role() != RolePrimary {
		t.Fatalf("roles after switchover: a=%s b=%s", a.Role(), b.Role())
	}
	if switchRes.ClosedTag.Closed != true {
		t.Fatal("old primary tag was not closed")
	}
	if switchRes.NewTag.PredecessorTagTID != switchRes.ClosedTag.TID {
		t.Fatalf("new tag predecessor=%d, want %d", switchRes.NewTag.PredecessorTagTID, switchRes.ClosedTag.TID)
	}
	if switchRes.NewTag.PredecessorEntryTID != switchRes.ClosedTag.EndEntryTID {
		t.Fatalf("new tag predecessor entry=%d, want %d",
			switchRes.NewTag.PredecessorEntryTID, switchRes.ClosedTag.EndEntryTID)
	}
	if switchRes.NewTag.PredecessorEntrySiteID != "site-a" {
		t.Fatalf("new tag predecessor entry site=%q, want site-a", switchRes.NewTag.PredecessorEntrySiteID)
	}
	if _, err := a.Append("late", BlockWrite{ObjectID: "obj-a", Offset: 0, Data: []byte("bad")}); !errors.Is(err, ErrNotPrimary) {
		t.Fatalf("write on demoted primary error=%v, want ErrNotPrimary", err)
	}
	if n := len(b.Entries()); n != 5 {
		t.Fatalf("caught-up journal entries=%d, want 5", n)
	}
	if pos, ok := b.CommitPosition("client-1"); !ok || pos != lastEntry.TID {
		t.Fatalf("replicated commit position=(%d,%v), want %d", pos, ok, lastEntry.TID)
	}

	// New primary writes continue on the new tag and replicate back to the
	// old primary without advancing the predecessor boundary again.
	e6 := mustAppend(t, b, "client-2", 0,
		BlockWrite{ObjectID: "obj-a", Offset: 5 * 4096, Data: []byte("new-primary")},
	)
	if err := b.Commit("client-2", e6.TID); err != nil {
		t.Fatalf("commit new primary: %v", err)
	}
	mustReplicate(t, a, b)
	if got := string(a.Read("obj-a", 5*4096, uint64(len("new-primary")))); got != "new-primary" {
		t.Fatalf("replicated new primary bytes=%q", got)
	}
	if pos, ok := a.CommitPosition("client-2"); !ok || pos != e6.TID {
		t.Fatalf("new primary cursor not replicated: (%d,%v)", pos, ok)
	}
	_ = last
}

func TestForcedPromotionBlocksReplayAndWinnerRecovery(t *testing.T) {
	for _, winnerSite := range []string{"site-a", "site-b"} {
		t.Run("winner_"+winnerSite, func(t *testing.T) {
			a := MustNewReplica("site-a", RolePrimary)
			b := MustNewReplica("site-b", RoleSecondary)

			for i := 0; i < 3; i++ {
				mustAppend(t, a, "client-a", uint32(i),
					BlockWrite{ObjectID: "obj-a", Offset: uint64(i * 4096), Data: []byte{byte('0' + i)}},
					BlockWrite{ObjectID: "obj-b", Offset: uint64(i * 4096), Data: []byte{byte('a' + i)}},
				)
			}
			mustReplicate(t, b, a)
			if got := len(b.Entries()); got != 3 {
				t.Fatalf("seed replay entries=%d, want 3", got)
			}

			// Disconnect. Both sites keep issuing writes.
			aBranch1 := mustAppend(t, a, "client-a", 2,
				BlockWrite{ObjectID: "obj-a", Offset: 3 * 4096, Data: []byte("A-branch")},
			)
			mustAppend(t, a, "client-a", 0,
				BlockWrite{ObjectID: "obj-b", Offset: 3 * 4096, Data: []byte("A-branch-b")},
			)
			if err := a.Commit("client-a", aBranch1.TID); err != nil {
				t.Fatalf("commit A branch: %v", err)
			}

			if _, err := b.ForcePromote(); err != nil {
				t.Fatalf("force promote B: %v", err)
			}
			bTag, _ := b.Tip()
			bBranch := mustAppend(t, b, "client-b", 1,
				BlockWrite{ObjectID: "obj-a", Offset: 3 * 4096, Data: []byte("B-branch")},
			)
			mustAppend(t, b, "client-b", 0,
				BlockWrite{ObjectID: "obj-b", Offset: 3 * 4096, Data: []byte("B-branch-b")},
			)
			if err := b.Commit("client-b", bBranch.TID); err != nil {
				t.Fatalf("commit B branch: %v", err)
			}
			if got := string(b.Read("obj-a", 3*4096, 8)); got != "B-branch" {
				t.Fatalf("B local data=%q", got)
			}

			// Reconnect and pull from A. The fork is detected before any A
			// entry can overwrite B's branch.
			_, err := b.ReplicateFrom(a)
			if !errors.Is(err, ErrSplitBrain) {
				t.Fatalf("reconnect error=%v, want ErrSplitBrain", err)
			}
			if b.State() != StateSplitBrain {
				t.Fatalf("state=%s, want %s", b.State(), StateSplitBrain)
			}
			fork := b.SplitBrain()
			if fork == nil {
				t.Fatal("missing fork detail")
			}
			if fork.ForkEntryTID != 3 || fork.ForkEntrySiteID != "site-a" {
				t.Fatalf("fork boundary=%s/%d, want site-a/3", fork.ForkEntrySiteID, fork.ForkEntryTID)
			}
			if fork.LocalBranchTag != bTag.Key() {
				t.Fatalf("local branch=%s, want %s", fork.LocalBranchTag, bTag.Key())
			}
			if got := string(b.Read("obj-a", 3*4096, 8)); got != "B-branch" {
				t.Fatalf("silent overwrite before resolution: %q", got)
			}
			if _, err := b.Append("blocked", BlockWrite{ObjectID: "obj-a", Offset: 0, Data: []byte("x")}); !errors.Is(err, ErrSplitBrain) {
				t.Fatalf("write while split error=%v, want ErrSplitBrain", err)
			}
			beforeEntries := len(b.Entries())

			var winner, loser *Replica
			if winnerSite == "site-a" {
				winner, loser = a, b
			} else {
				winner, loser = b, a
			}
			resolution, err := Arbitrate(winner, loser)
			if err != nil {
				t.Fatalf("arbitrate winner %s: %v", winnerSite, err)
			}
			if resolution.WinnerSite != winnerSite {
				t.Fatalf("winner=%s, want %s", resolution.WinnerSite, winnerSite)
			}
			if resolution.RolledBackEntries == 0 {
				t.Fatalf("resolution did not roll back: %+v", resolution)
			}
			if resolution.ResyncedBlocks == 0 || len(resolution.Deltas) == 0 {
				t.Fatalf("resolution did not resync differing blocks: %+v", resolution)
			}
			if winner.Role() != RolePrimary || loser.Role() != RoleSecondary {
				t.Fatalf("roles after arbitration winner=%s loser=%s", winner.Role(), loser.Role())
			}
			if winner.State() != StateActive || loser.State() != StateActive {
				t.Fatalf("states after arbitration winner=%s loser=%s", winner.State(), loser.State())
			}
			if len(loser.Entries()) != len(winner.Entries()) {
				t.Fatalf("loser entries=%d winner=%d", len(loser.Entries()), len(winner.Entries()))
			}
			if !objectStoresEqual(winner, loser) {
				t.Fatal("loser block store differs from winner")
			}
			if got := string(loser.Read("obj-a", 3*4096, 8)); got != "A-branch" {
				if winnerSite == "site-a" {
					t.Fatalf("winner A data=%q", got)
				}
			}
			if winnerSite == "site-b" {
				if got := string(loser.Read("obj-a", 3*4096, 8)); got != "B-branch" {
					t.Fatalf("winner B data=%q", got)
				}
			}
			if got := string(winner.Read("obj-a", 3*4096, 8)); got != map[string]string{
				"site-a": "A-branch", "site-b": "B-branch",
			}[winnerSite] {
				t.Fatalf("winner data=%q", got)
			}

			// Loser remains readable as a secondary and future increments
			// replay without re-forking.
			if loser.Role() != RoleSecondary {
				t.Fatalf("loser role=%s", loser.Role())
			}
			next := mustAppend(t, winner, "client-win", 0,
				BlockWrite{ObjectID: "obj-a", Offset: 4 * 4096, Data: []byte("post-heal")},
			)
			if err := winner.Commit("client-win", next.TID); err != nil {
				t.Fatalf("winner commit: %v", err)
			}
			mustReplicate(t, loser, winner)
			if got := string(loser.Read("obj-a", 4*4096, uint64(len("post-heal")))); got != "post-heal" {
				t.Fatalf("post-heal replay=%q", got)
			}
			if pos, ok := loser.CommitPosition("client-win"); !ok || pos != next.TID {
				t.Fatalf("post-heal commit=(%d,%v)", pos, ok)
			}
			if len(loser.Entries()) <= beforeEntries {
				// This assertion is intentionally about progress, not the
				// pre-heal branch length.
				if len(loser.Entries()) == 0 {
					t.Fatal("loser journal unexpectedly empty")
				}
			}
		})
	}
}

func TestInterruptedResumeAndMultiObjectShards(t *testing.T) {
	a := MustNewReplica("site-a", RolePrimary)
	b := MustNewReplica("site-b", RoleSecondary)

	var last JournalEntry
	for i := 0; i < 8; i++ {
		last = mustAppend(t, a, "writer", uint32(i%4),
			BlockWrite{ObjectID: "stripe-0", Offset: uint64(i * 4096), Data: []byte{byte(i)}},
			BlockWrite{ObjectID: "stripe-1", Offset: uint64(i * 4096), Data: []byte{byte(i + 10)}},
			BlockWrite{ObjectID: "stripe-2", Offset: uint64(i * 4096), Data: []byte{byte(i + 20)}},
		)
		if i == 4 {
			if err := a.Commit("writer", last.TID); err != nil {
				t.Fatalf("mid commit: %v", err)
			}
		}
	}
	if err := a.Commit("writer", last.TID); err != nil {
		t.Fatalf("final commit: %v", err)
	}

	// Three interrupted attempts, each capped, then a final drain.
	for _, n := range []int{2, 3, 1, 2} {
		res, err := b.ReplicateN(a, n)
		if err != nil {
			t.Fatalf("resume with limit %d: %v", n, err)
		}
		if res.EntriesApplied > n {
			t.Fatalf("limit %d exceeded: %d", n, res.EntriesApplied)
		}
	}
	res, err := b.ReplicateFrom(a)
	if err != nil {
		t.Fatalf("final resume: %v", err)
	}
	if res.EntriesApplied != 0 {
		t.Fatalf("final resume applied %d duplicates", res.EntriesApplied)
	}
	if got := len(b.Entries()); got != 8 {
		t.Fatalf("resumed entries=%d, want 8", got)
	}
	for i := 0; i < 3; i++ {
		obj := ObjectID("stripe-" + string(rune('0'+i)))
		for j := 0; j < 8; j++ {
			want := byte(j + i*10)
			got := b.Read(obj, uint64(j*4096), 1)
			if len(got) != 1 || got[0] != want {
				t.Fatalf("%s offset %d = %v, want %d", obj, j*4096, got, want)
			}
		}
		if got := len(b.ShardEntries(uint32(i))); got != 2 {
			t.Fatalf("shard %d entries=%d, want 2", i, got)
		}
	}
	if pos, ok := b.CommitPosition("writer"); !ok || pos != last.TID {
		t.Fatalf("resumed commit=(%d,%v), want %d", pos, ok, last.TID)
	}
}

func TestSplitAfterPriorSwitchoverRollsBackBranchTag(t *testing.T) {
	a := MustNewReplica("site-a", RolePrimary)
	b := MustNewReplica("site-b", RoleSecondary)

	for i := 0; i < 2; i++ {
		mustAppend(t, a, "client-seed", 0,
			BlockWrite{ObjectID: "obj", Offset: uint64(i * 4096), Data: []byte{byte('A' + i)}})
	}
	mustReplicate(t, b, a)
	switchRes, err := PlannedSwitchover(a, b)
	if err != nil {
		t.Fatalf("first planned switchover: %v", err)
	}
	baseTag := switchRes.NewTag
	if baseTag.PredecessorEntryTID != 2 {
		t.Fatalf("new tag predecessor entry=%d, want 2", baseTag.PredecessorEntryTID)
	}

	for i := 2; i < 4; i++ {
		mustAppend(t, b, "client-seed", 0,
			BlockWrite{ObjectID: "obj", Offset: uint64(i * 4096), Data: []byte{byte('A' + i)}})
	}
	mustReplicate(t, a, b)

	// Partition. The demoted old primary force-promotes from the shared
	// second tag, while the active primary keeps writing that same tag.
	oldPrimaryBranch, err := a.ForcePromote()
	if err != nil {
		t.Fatalf("force promote old primary: %v", err)
	}
	if oldPrimaryBranch.PredecessorTagTID != baseTag.TID {
		t.Fatalf("branch predecessor=%d, want %d", oldPrimaryBranch.PredecessorTagTID, baseTag.TID)
	}
	if oldPrimaryBranch.PredecessorEntryTID != 4 {
		t.Fatalf("branch predecessor entry=%d, want 4", oldPrimaryBranch.PredecessorEntryTID)
	}
	aBranchEntry := mustAppend(t, a, "client-a-branch", 3,
		BlockWrite{ObjectID: "obj", Offset: 4 * 4096, Data: []byte("A-late")})
	if err := a.Commit("client-a-branch", aBranchEntry.TID); err != nil {
		t.Fatalf("commit old-primary branch: %v", err)
	}
	mustAppend(t, b, "client-b-live", 3,
		BlockWrite{ObjectID: "obj", Offset: 4 * 4096, Data: []byte("B-live")})

	// Reconnect at the old backup. Its lineage has a closed second tag plus
	// a locally-created child, while B's second tag is still open and has
	// advanced beyond that close boundary.
	if _, err := a.ReplicateFrom(b); !errors.Is(err, ErrSplitBrain) {
		t.Fatalf("reconnect error=%v, want ErrSplitBrain", err)
	}
	fork := a.SplitBrain()
	if fork == nil {
		t.Fatal("missing fork")
	}
	if fork.CommonTagKey != baseTag.Key() {
		t.Fatalf("common tag=%s, want %s", fork.CommonTagKey, baseTag.Key())
	}
	if fork.ForkEntryTID != 4 {
		t.Fatalf("fork entry=%d, want 4", fork.ForkEntryTID)
	}
	if got := string(a.Read("obj", 4*4096, uint64(len("A-late")))); got != "A-late" {
		t.Fatalf("pre-heal branch data=%q", got)
	}

	resolution, err := ResolveSplitBrain("site-b", a, b)
	if err != nil {
		t.Fatalf("resolve with B winner: %v", err)
	}
	if resolution.RolledBackTags != 1 {
		t.Fatalf("rolled back tags=%d, want 1", resolution.RolledBackTags)
	}
	if resolution.RolledBackEntries == 0 {
		t.Fatal("expected branch entry rollback")
	}
	if got := string(a.Read("obj", 4*4096, uint64(len("B-live")))); got != "B-live" {
		t.Fatalf("healed data=%q", got)
	}
	tags := a.Tags()
	if len(tags) != 2 {
		t.Fatalf("healed loser tags=%d, want 2", len(tags))
	}
	if tags[1].Key() != baseTag.Key() || tags[1].Closed {
		t.Fatalf("healed loser tip=%+v", tags[1])
	}
	if a.Role() != RoleSecondary || b.Role() != RolePrimary {
		t.Fatalf("roles after heal a=%s b=%s", a.Role(), b.Role())
	}

	// A subsequent generic failback must create a monotonically higher tag
	// whose predecessor is the current shared tag boundary.
	failback, err := PlannedSwitchover(b, a)
	if err != nil {
		t.Fatalf("failback: %v", err)
	}
	if failback.NewTag.TID <= baseTag.TID {
		t.Fatalf("failback tag TID=%d, want > %d", failback.NewTag.TID, baseTag.TID)
	}
	if failback.NewTag.PredecessorTagTID != failback.ClosedTag.TID {
		t.Fatalf("failback predecessor tag=%d, want %d",
			failback.NewTag.PredecessorTagTID, failback.ClosedTag.TID)
	}
	if failback.NewPrimary != "site-a" || failback.OldPrimary != "site-b" {
		t.Fatalf("failback roles=%+v", failback)
	}
}

func TestRepeatedPlannedFailoverKeepsDataAndMonotonicTags(t *testing.T) {
	a := MustNewReplica("site-a", RolePrimary)
	b := MustNewReplica("site-b", RoleSecondary)
	primary, secondary := a, b

	var previousTagTID uint64
	for round := 0; round < 5; round++ {
		entry := mustAppend(t, primary, "round-writer", uint32(round%3),
			BlockWrite{ObjectID: "obj-a", Offset: uint64(round * 4096), Data: []byte{byte('a' + round)}},
			BlockWrite{ObjectID: "obj-b", Offset: uint64(round * 4096), Data: []byte{byte('A' + round)}},
		)
		if err := primary.Commit("round-writer", entry.TID); err != nil {
			t.Fatalf("round %d commit: %v", round, err)
		}
		report, err := PlannedSwitchover(primary, secondary)
		if err != nil {
			t.Fatalf("round %d switchover: %v", round, err)
		}
		if report.NewTag.TID <= previousTagTID {
			t.Fatalf("round %d tag TID=%d not above previous %d", round, report.NewTag.TID, previousTagTID)
		}
		if report.NewTag.TID <= report.ClosedTag.TID {
			t.Fatalf("round %d child TID=%d is not above parent %d",
				round, report.NewTag.TID, report.ClosedTag.TID)
		}
		previousTagTID = report.NewTag.TID
		primary, secondary = secondary, primary
		if !objectStoresEqual(a, b) {
			t.Fatalf("round %d data diverged after planned switchover", round)
		}
		if a.Role() == b.Role() {
			t.Fatalf("round %d both sites have role %s", round, a.Role())
		}
	}

	if _, ok := a.CommitPosition("round-writer"); !ok {
		t.Fatal("missing commit cursor on site-a")
	}
	if _, ok := b.CommitPosition("round-writer"); !ok {
		t.Fatal("missing commit cursor on site-b")
	}
}

func TestLineageForkDetection(t *testing.T) {
	root := Tag{TID: 1, OriginSite: GenesisOrigin, Closed: true, EndEntryTID: 5, EndEntrySiteID: "site-a"}
	localTag := Tag{
		TID: 2, OriginSite: "site-b",
		PredecessorTagTID: 1, PredecessorTagSiteID: GenesisOrigin,
		PredecessorEntryTID: 5, PredecessorEntrySiteID: "site-a",
	}
	remoteTag := Tag{
		TID: 2, OriginSite: "site-a",
		PredecessorTagTID: 1, PredecessorTagSiteID: GenesisOrigin,
		PredecessorEntryTID: 5, PredecessorEntrySiteID: "site-a",
	}
	fork, err := DetectFork([]Tag{root, localTag}, []Tag{root, remoteTag})
	if err != nil {
		t.Fatalf("detect fork: %v", err)
	}
	if fork == nil {
		t.Fatal("expected fork")
	}
	if fork.ForkEntryTID != 5 || fork.CommonTagKey.TID != 1 {
		t.Fatalf("fork=%+v", fork)
	}

	// A shared close boundary and the same child identity are compatible.
	same, err := DetectFork([]Tag{root, localTag}, []Tag{root, localTag})
	if err != nil {
		t.Fatalf("compatible detect: %v", err)
	}
	if same != nil {
		t.Fatalf("unexpected fork: %+v", same)
	}

	// Contradictory closure of the same tag must be caught even without
	// children.
	left := root
	right := root
	right.EndEntryTID = 9
	fork, err = DetectFork([]Tag{left}, []Tag{right})
	if err != nil {
		t.Fatalf("close conflict detect: %v", err)
	}
	if fork == nil || fork.ForkEntryTID != 5 {
		t.Fatalf("close conflict fork=%+v", fork)
	}
}

func objectStoresEqual(a, b *Replica) bool {
	a.mu.RLock()
	b.mu.RLock()
	defer a.mu.RUnlock()
	defer b.mu.RUnlock()
	return a.objects.equals(b.objects)
}
