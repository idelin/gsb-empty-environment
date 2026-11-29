package cassandra

import (
	"errors"
	"testing"
)

func testRF() map[string]int {
	return map[string]int{"dc1": 3, "dc2": 3}
}

func TestBlockForAllLevels(t *testing.T) {
	rf := testRF()
	cases := []struct {
		cl    ConsistencyLevel
		total int
		perDC map[string]int
	}{
		{ONE, 1, map[string]int{"dc1": 0, "dc2": 0}},
		{QUORUM, 4, map[string]int{"dc1": 0, "dc2": 0}},
		{LOCAL_QUORUM, 2, map[string]int{"dc1": 2, "dc2": 0}},
		{EACH_QUORUM, 4, map[string]int{"dc1": 2, "dc2": 2}},
		{ALL, 6, map[string]int{"dc1": 3, "dc2": 3}},
	}
	for _, tc := range cases {
		req, err := BlockFor(tc.cl, rf, "dc1")
		if err != nil {
			t.Fatalf("%s: %v", tc.cl, err)
		}
		if req.TotalRequired() != tc.total {
			t.Fatalf("%s: total = %d, want %d", tc.cl, req.TotalRequired(), tc.total)
		}
		got := req.PerDCRequired()
		for dc, want := range tc.perDC {
			if got[dc] != want {
				t.Fatalf("%s: dc %s requires %d, want %d", tc.cl, dc, got[dc], want)
			}
		}
	}
}

func TestEachQuorumRejectsShortDatacenter(t *testing.T) {
	topology := testTopology(t)
	req, err := BlockFor(EACH_QUORUM, testRF(), "dc1")
	if err != nil {
		t.Fatalf("BlockFor: %v", err)
	}
	// dc2 only has one ack while dc1 has all three: surplus dc1 votes must
	// never cover the dc2 shortfall.
	acks := []string{"dc1-a", "dc1-b", "dc1-c", "dc2-a"}
	if req.Satisfied(topology, acks) {
		t.Fatal("EACH_QUORUM must fail when one datacenter is below its quorum")
	}
	err = req.Check(topology, "write", acks)
	var consistencyErr *ConsistencyError
	if !errors.As(err, &consistencyErr) {
		t.Fatalf("expected ConsistencyError, got %v", err)
	}
	if !errors.Is(err, ErrUnavailable) {
		t.Fatal("ConsistencyError must wrap ErrUnavailable")
	}
	if consistencyErr.PerDCAchieved["dc2"] != 1 || consistencyErr.PerDCRequired["dc2"] != 2 {
		t.Fatalf("unexpected per-DC accounting: %+v", consistencyErr)
	}

	// Both DCs reach quorum: success.
	okAcks := []string{"dc1-a", "dc1-b", "dc2-a", "dc2-b"}
	if err := req.Check(topology, "write", okAcks); err != nil {
		t.Fatalf("both-DC quorum must pass: %v", err)
	}
}

func TestLocalQuorumIgnoresRemoteVotes(t *testing.T) {
	topology := testTopology(t)
	req, err := BlockFor(LOCAL_QUORUM, testRF(), "dc1")
	if err != nil {
		t.Fatalf("BlockFor: %v", err)
	}
	// All three remote nodes are up but local DC has only one ack.
	remoteHeavy := []string{"dc1-a", "dc2-a", "dc2-b", "dc2-c"}
	if req.Satisfied(topology, remoteHeavy) {
		t.Fatal("LOCAL_QUORUM must not let remote votes substitute for local quorum")
	}
	localQuorum := []string{"dc1-a", "dc1-b", "dc2-a"}
	if !req.Satisfied(topology, localQuorum) {
		t.Fatal("local quorum plus any remote vote must satisfy LOCAL_QUORUM")
	}
}

func TestOneQuorumAllAndDuplicateVotes(t *testing.T) {
	topology := testTopology(t)
	oneReq, _ := BlockFor(ONE, testRF(), "dc1")
	if !oneReq.Satisfied(topology, []string{"dc2-c"}) {
		t.Fatal("ONE must be satisfied by any single replica")
	}

	allReq, _ := BlockFor(ALL, testRF(), "dc1")
	if allReq.Satisfied(topology, []string{"dc1-a", "dc1-b", "dc1-c", "dc2-a", "dc2-b"}) {
		t.Fatal("ALL needs every replica")
	}
	// Duplicate addresses count once.
	duplicates := []string{"dc1-a", "dc1-a", "dc1-b", "dc1-c", "dc2-a", "dc2-b", "dc2-c"}
	if !allReq.Satisfied(topology, duplicates) {
		t.Fatal("duplicate acks must be de-duplicated but still satisfy ALL")
	}

	quorumReq, _ := BlockFor(QUORUM, testRF(), "dc1")
	replicas := []string{"dc1-a", "dc1-b", "dc1-c", "dc2-a", "dc2-b", "dc2-c"}
	if quorumReq.ContactCount(topology, replicas) != 4 {
		t.Fatal("QUORUM read should contact block-for replicas")
	}
	if quorumReq.ContactCount(topology, replicas[:2]) != 2 {
		t.Fatal("contact count must be capped by replica set size")
	}
	eachReq, _ := BlockFor(EACH_QUORUM, testRF(), "dc1")
	if got := eachReq.ContactCount(topology, replicas); got != 4 {
		t.Fatalf("EACH_QUORUM must contact a quorum in each DC: got %d, want 4", got)
	}
	allReq2, _ := BlockFor(ALL, testRF(), "dc1")
	if got := allReq2.ContactCount(topology, replicas); got != 6 {
		t.Fatalf("ALL must contact every replica: got %d", got)
	}
}

func TestLocalQuorumWithoutLocalDCFails(t *testing.T) {
	if _, err := BlockFor(LOCAL_QUORUM, testRF(), "dc-unknown"); err == nil {
		t.Fatal("LOCAL_QUORUM without a configured local DC must fail")
	}
}
