package peering

import (
	"testing"
)

func ver(epoch, seq uint64) Version { return Version{Epoch: Epoch(epoch), Seq: seq} }

func pver(epoch, seq uint64) *Version {
	v := ver(epoch, seq)
	return &v
}

func wr(epoch, seq uint64, object string, prior *Version) LogEntry {
	return LogEntry{Version: ver(epoch, seq), Object: object, Op: OpWrite, PriorVersion: prior}
}

func rm(epoch, seq uint64, object string, prior *Version) LogEntry {
	return LogEntry{Version: ver(epoch, seq), Object: object, Op: OpDelete, PriorVersion: prior}
}

func meta(last, complete, tail Version, les uint64) PgInfo {
	return PgInfo{
		LastUpdate:       last,
		LastComplete:     complete,
		LogTail:          tail,
		LastEpochStarted: Epoch(les),
	}
}

func mustRun(t *testing.T, in Input) Result {
	t.Helper()
	res, err := Run(in)
	if err != nil {
		t.Fatalf("Run() failed: %v", err)
	}
	return res
}

func replicaFor(t *testing.T, res Result, osd OSDID) ReplicaPlan {
	t.Helper()
	for _, p := range res.Replicas {
		if p.OSD == osd {
			return p
		}
	}
	t.Fatalf("no repair plan for %s in result:\n%s", osd, res.Report())
	return ReplicaPlan{}
}

func wantState(t *testing.T, res Result, want State) {
	t.Helper()
	if res.State != want {
		t.Fatalf("state = %s, want %s\n%s", res.State, want, res.Report())
	}
}

func wantVersions(t *testing.T, got []Version, want ...Version) {
	t.Helper()
	if len(got) != len(want) {
		t.Fatalf("got %d versions %v, want %d %v", len(got), got, len(want), want)
	}
	for i := range want {
		if !got[i].Equal(want[i]) {
			t.Fatalf("version[%d] = %s, want %s (full: %v)", i, got[i], want[i], got)
		}
	}
}

func copyLog(entries []LogEntry) []LogEntry {
	return append([]LogEntry(nil), entries...)
}
