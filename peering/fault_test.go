package peering

import (
	"strings"
	"testing"
)

// cluster is a tiny model of a PG's replicas used to drive peering through a
// fault sequence. Only what peering is allowed to see is exported to Input.
type cluster struct {
	logs  map[OSDID][]LogEntry
	infos map[OSDID]PgInfo
	acked []LogEntry
}

func newCluster() *cluster {
	return &cluster{
		logs:  make(map[OSDID][]LogEntry),
		infos: make(map[OSDID]PgInfo),
	}
}

// write applies an operation to every listed replica. ack records that the
// client was told the write was committed, which is the invariant peering must
// preserve.
func (c *cluster) write(osds []OSDID, e LogEntry, ack bool) {
	for _, o := range osds {
		info := c.infos[o]
		c.logs[o] = append(c.logs[o], e)
		if info.LogTail.IsZero() {
			info.LogTail = e.Version
		}
		if e.Version.After(info.LastUpdate) {
			info.LastUpdate = e.Version
		}
		c.infos[o] = info
	}
	if ack {
		c.acked = append(c.acked, e)
	}
}

func (c *cluster) complete(osds []OSDID, v Version, epoch uint64) {
	for _, o := range osds {
		info := c.infos[o]
		info.LastComplete = v
		info.LastEpochStarted = Epoch(epoch)
		c.infos[o] = info
	}
}

func (c *cluster) start(osd OSDID, epoch uint64) {
	c.infos[osd] = PgInfo{LastEpochStarted: Epoch(epoch)}
}

func (c *cluster) kill(osds ...OSDID) {
	for _, o := range osds {
		delete(c.infos, o)
		delete(c.logs, o)
	}
}

func (c *cluster) catchUp(from, to OSDID, complete Version, epoch uint64) {
	c.logs[to] = copyLog(c.logs[from])
	info := c.infos[to]
	info.LastUpdate = c.infos[from].LastUpdate
	info.LogTail = c.infos[from].LogTail
	info.LastComplete = complete
	info.LastEpochStarted = Epoch(epoch)
	c.infos[to] = info
}

func (c *cluster) input(epoch uint64, acting []OSDID, past []Interval) Input {
	in := Input{
		Epoch:         Epoch(epoch),
		Up:            append([]OSDID(nil), acting...),
		Acting:        append([]OSDID(nil), acting...),
		MinSize:       2,
		PastIntervals: past,
		Infos:         make(map[OSDID]PgInfo),
		Logs:          make(map[OSDID][]LogEntry),
	}
	for _, o := range acting {
		if info, ok := c.infos[o]; ok {
			in.Infos[o] = info
			if log, ok := c.logs[o]; ok {
				in.Logs[o] = copyLog(log)
			}
		}
	}
	return in
}

// checkNoAckedLoss asserts the headline invariant: whenever peering activates,
// the authoritative log can produce every write a client was told was
// committed.
func (c *cluster) checkNoAckedLoss(t *testing.T, res Result) {
	t.Helper()
	if res.State != StateActive {
		// Refusing to activate is the safe answer; nothing can be lost
		// silently because the PG never serves.
		return
	}
	authLog := indexLog(c.logs[res.Authority.OSD])
	for _, e := range c.acked {
		if !Covers(res.Authority.Info, authLog, e.Version, e) {
			t.Fatalf("acknowledged %s is not covered by authority %s (log_tail=%s last_complete=%s)\n%s",
				e, res.Authority.OSD, res.Authority.Info.LogTail,
				res.Authority.Info.LastComplete, res.Report())
		}
	}
}

// TestContinuousDiskFailureKeepsAcknowledgedWrites walks a PG through a
// topology- and failure-heavy sequence and checks the no-loss invariant at
// every step.
func TestContinuousDiskFailureKeepsAcknowledgedWrites(t *testing.T) {
	c := newCluster()

	// Epoch 2: three replicas hold the same two objects.
	for _, osd := range []OSDID{1, 2, 3} {
		c.start(osd, 2)
	}
	c.write([]OSDID{1, 2, 3}, wr(2, 1, "a", nil), true)
	c.write([]OSDID{1, 2, 3}, wr(2, 2, "b", nil), true)
	c.complete([]OSDID{1, 2, 3}, ver(2, 2), 2)

	past := []Interval{{Start: 1, End: 3, Acting: []OSDID{1, 2, 3}, MaybeWentRW: true}}
	res := mustRun(t, c.input(3, []OSDID{1, 2, 3}, past))
	wantState(t, res, StateActive)
	c.checkNoAckedLoss(t, res)

	// Epoch 3: osd.3 dies after the primary acknowledged two writes on
	// osd.1 and osd.2 only. A fresh osd.4 replaces it.
	c.write([]OSDID{1, 2}, wr(3, 1, "c", nil), true)
	c.write([]OSDID{1, 2}, wr(3, 2, "d", nil), true)
	c.complete([]OSDID{1, 2}, ver(3, 2), 3)
	c.kill(3)
	c.start(4, 4)

	past = append(past, Interval{Start: 3, End: 4, Acting: []OSDID{1, 2, 4}, MaybeWentRW: true})
	res = mustRun(t, c.input(4, []OSDID{1, 2, 4}, past))
	wantState(t, res, StateActive)
	if p := replicaFor(t, res, 4); p.Mode != ModeBackfill {
		t.Fatalf("osd.4 should backfill, got %+v", p)
	}
	c.checkNoAckedLoss(t, res)

	// osd.4 finishes; osd.1 dies after one more acknowledged write.
	c.catchUp(1, 4, ver(3, 2), 4)
	c.write([]OSDID{1, 2}, wr(4, 1, "e", nil), true)
	c.kill(1)
	c.start(5, 5)

	past = append(past, Interval{Start: 4, End: 5, Acting: []OSDID{1, 2, 4}, MaybeWentRW: true})
	res = mustRun(t, c.input(5, []OSDID{2, 4, 5}, past))
	wantState(t, res, StateActive)
	if res.Authority.OSD != 2 {
		t.Fatalf("authority = %s, want osd.2", res.Authority.OSD)
	}
	if p := replicaFor(t, res, 4); p.Mode != ModeLogRecovery ||
		len(p.Missing) != 1 || p.Missing[0].Object != "e" {
		t.Fatalf("osd.4 should replay exactly the missing e: %+v", p)
	}
	c.checkNoAckedLoss(t, res)

	// Epoch 5: one more acknowledged write, then osd.2 dies too. Every
	// member of the original 1..3 generation is now gone, so peering must
	// refuse to activate instead of pretending the writes survived.
	c.write([]OSDID{2, 4}, wr(5, 1, "f", nil), true)
	c.kill(2)
	c.start(6, 6)

	past = append(past, Interval{Start: 5, End: 6, Acting: []OSDID{2, 4, 5}, MaybeWentRW: true})
	res = mustRun(t, c.input(6, []OSDID{4, 5, 6}, past))
	wantState(t, res, StateIncomplete)
	if len(res.Reasons) != 1 || !strings.Contains(res.Reasons[0], "[1,3)") {
		t.Fatalf("expected the vanished 1..3 generation to be blamed:\n%s", res.Report())
	}
	c.checkNoAckedLoss(t, res)
}

// TestSplitBrainIntervals checks that a chain of intervals, some of which
// never went rw, is judged per interval: only intervals that could have
// accepted writes can make the PG incomplete.
func TestSplitBrainIntervals(t *testing.T) {
	past := []Interval{
		{Start: 1, End: 3, Acting: []OSDID{1, 2, 3}, MaybeWentRW: false},
		{Start: 3, End: 5, Acting: []OSDID{4, 5, 6}, MaybeWentRW: true},
		{Start: 5, End: 7, Acting: []OSDID{4, 5, 7}, MaybeWentRW: true},
	}
	in := Input{
		Epoch:         8,
		Up:            []OSDID{4, 5, 7},
		Acting:        []OSDID{4, 5, 7},
		MinSize:       2,
		PastIntervals: past,
		Infos: map[OSDID]PgInfo{
			4: meta(ver(6, 4), ver(6, 4), ver(5, 1), 6),
			5: meta(ver(6, 4), ver(6, 4), ver(5, 1), 6),
			7: meta(ver(6, 4), ver(6, 4), ver(5, 1), 6),
		},
		Logs: map[OSDID][]LogEntry{
			4: {wr(5, 1, "p", nil), wr(6, 1, "q", nil)},
			5: {wr(5, 1, "p", nil), wr(6, 1, "q", nil)},
			7: {wr(5, 1, "p", nil), wr(6, 1, "q", nil)},
		},
	}
	res := mustRun(t, in)
	wantState(t, res, StateActive)
	if len(res.Reasons) != 0 {
		t.Fatalf("a ro-only interval must not block activation: %v", res.Reasons)
	}

	// A different split brain: the 10,11,12 generation went rw and is
	// completely gone, while the 4,5,7 generation that followed is healthy.
	// The dead rw interval is fatal even though a later one overlaps it.
	in.PastIntervals = []Interval{
		{Start: 1, End: 3, Acting: []OSDID{1, 2, 3}, MaybeWentRW: false},
		{Start: 3, End: 5, Acting: []OSDID{10, 11, 12}, MaybeWentRW: true},
		{Start: 5, End: 8, Acting: []OSDID{4, 5, 7}, MaybeWentRW: true},
	}
	res = mustRun(t, in)
	wantState(t, res, StateIncomplete)
	if len(res.Reasons) != 1 || !strings.Contains(res.Reasons[0], "[3,5)") {
		t.Fatalf("expected the vanished 10..12 generation to be blamed:\n%s", res.Report())
	}
}

func TestActingBelowMinSizeRefusesToServe(t *testing.T) {
	in := Input{
		Epoch:   4,
		Up:      []OSDID{1},
		Acting:  []OSDID{1},
		MinSize: 2,
		Infos:   map[OSDID]PgInfo{1: {}},
	}
	res := mustRun(t, in)
	wantState(t, res, StateIncomplete)
	if len(res.Reasons) != 1 || !strings.Contains(res.Reasons[0], "min_size") {
		t.Fatalf("expected a min_size reason, got %v", res.Reasons)
	}
}

func TestReportIsReadable(t *testing.T) {
	oldPrimary := []LogEntry{
		wr(5, 44, "x", nil),
		wr(5, 45, "y", nil),
		wr(5, 46, "a", nil),
	}
	newBranch := []LogEntry{
		wr(5, 44, "x", nil),
		wr(5, 45, "y", nil),
		wr(6, 46, "c", nil),
	}
	in := Input{
		Epoch: 6, Up: []OSDID{1, 2, 3}, Acting: []OSDID{1, 2, 3}, MinSize: 2,
		PastIntervals: []Interval{{Start: 1, End: 6, Acting: []OSDID{1, 2, 3}, MaybeWentRW: true}},
		Infos: map[OSDID]PgInfo{
			1: meta(ver(5, 46), ver(5, 45), ver(5, 44), 5),
			2: meta(ver(6, 46), ver(5, 45), ver(5, 44), 6),
			3: meta(ver(6, 46), ver(5, 45), ver(5, 44), 6),
		},
		Logs: map[OSDID][]LogEntry{1: oldPrimary, 2: newBranch, 3: copyLog(newBranch)},
	}
	got := mustRun(t, in).Report()
	for _, want := range []string{
		"peering epoch 6: active",
		"authority: osd.2",
		"replica osd.1: log-recovery",
		"divergent: 5'46 write \"a\"",
		"rollback \"a\" from 5'46 to remove",
		"missing \"c\" 6'46",
	} {
		if !strings.Contains(got, want) {
			t.Fatalf("report missing %q:\n%s", want, got)
		}
	}
}
