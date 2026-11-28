package ctverify

import (
	"crypto"
	"crypto/ecdsa"
	"crypto/elliptic"
	"crypto/rand"
	"crypto/sha256"
	"crypto/x509"
	"testing"
	"time"
)

func fixedLeaf(ts uint64) *MerkleTreeLeaf {
	return &MerkleTreeLeaf{
		Version:   SCTVersionV1,
		EntryType: X509EntryType,
		Timestamp: ts,
		X509Cert:  []byte("cert-bytes"),
	}
}

func TestEvaluateSCTSetDiversity(t *testing.T) {
	opA1 := mustECDSALog(t, "operator-a")
	opA2 := mustECDSALog(t, "operator-a")
	opB := mustECDSALog(t, "operator-b")
	opC := mustRSALog(t, "operator-c")
	store, err := NewLogStore(opA1.info, opA2.info, opB.info, opC.info)
	if err != nil {
		t.Fatal(err)
	}

	now := time.Unix(1_700_000_100, 0)
	ts := uint64(now.Add(-time.Minute).UnixMilli())
	policy := Policy{MinDistinctOperators: 3, AllowedClockSkew: 5 * time.Second, Now: func() time.Time { return now }}

	leaf := fixedLeaf(ts)
	entries := []SCTEntry{
		NewSCTEntry(makeSCT(t, opA1, leaf), leaf),
		NewSCTEntry(makeSCT(t, opB, leaf), leaf),
		NewSCTEntry(makeSCT(t, opC, leaf), leaf),
	}
	result := store.EvaluateSCTSet(policy, entries)
	if !result.DiversitySatisfied || result.AcceptedCount != 3 {
		t.Fatalf("expected 3 accepted distinct operators, got %d alerts=%v", result.AcceptedCount, result.Alerts)
	}

	// Two logs of the same operator count once for diversity.
	sameOp := Policy{MinDistinctOperators: 2, AllowedClockSkew: 5 * time.Second, Now: func() time.Time { return now }}
	sameEntries := []SCTEntry{
		NewSCTEntry(makeSCT(t, opA1, fixedLeaf(ts)), fixedLeaf(ts)),
		NewSCTEntry(makeSCT(t, opA2, fixedLeaf(ts)), fixedLeaf(ts)),
	}
	sameResult := store.EvaluateSCTSet(sameOp, sameEntries)
	if sameResult.DiversitySatisfied {
		t.Fatal("same operator must not satisfy two-operator diversity")
	}
	if !hasAlert(sameResult.Alerts, AlertInsufficientDiversity) {
		t.Fatal("missing diversity alert")
	}
}

func TestEvaluateSCTSetRejectsDuplicateLogID(t *testing.T) {
	log := mustECDSALog(t, "operator-a")
	store, err := NewLogStore(log.info)
	if err != nil {
		t.Fatal(err)
	}
	now := time.Unix(1_700_000_100, 0)
	ts := uint64(now.Add(-time.Minute).UnixMilli())
	policy := Policy{MinDistinctOperators: 1, AllowedClockSkew: time.Second, Now: func() time.Time { return now }}

	leaf := fixedLeaf(ts)
	sct1 := makeSCT(t, log, leaf)
	sct2 := makeSCT(t, log, leaf)
	result := store.EvaluateSCTSet(policy, []SCTEntry{
		NewSCTEntry(sct1, leaf),
		NewSCTEntry(sct2, leaf),
	})
	if result.AcceptedCount != 1 {
		t.Fatalf("expected exactly one accepted SCT, got %d", result.AcceptedCount)
	}
	if !hasAlert(result.Alerts, AlertDuplicateLog) {
		t.Fatalf("missing duplicate-log alert: %v", result.Alerts)
	}
}

func TestEvaluateSCTSetRejectsFutureTimestamp(t *testing.T) {
	log := mustECDSALog(t, "operator-a")
	store, err := NewLogStore(log.info)
	if err != nil {
		t.Fatal(err)
	}
	now := time.Unix(1_700_000_100, 0)
	// Timestamp one hour in the future, beyond a 10 second skew allowance.
	futureTS := uint64(now.Add(time.Hour).UnixMilli())
	leaf := fixedLeaf(futureTS)
	policy := Policy{MinDistinctOperators: 1, AllowedClockSkew: 10 * time.Second, Now: func() time.Time { return now }}

	result := store.EvaluateSCTSet(policy, []SCTEntry{NewSCTEntry(makeSCT(t, log, leaf), leaf)})
	if result.AcceptedCount != 0 {
		t.Fatal("future SCT must be rejected")
	}
	if !hasAlert(result.Alerts, AlertFutureTimestamp) {
		t.Fatalf("missing future-timestamp alert: %v", result.Alerts)
	}

	// Inside the skew window it is accepted.
	nearTS := uint64(now.Add(5 * time.Second).UnixMilli())
	nearLeaf := fixedLeaf(nearTS)
	okPolicy := Policy{MinDistinctOperators: 1, AllowedClockSkew: 10 * time.Second, Now: func() time.Time { return now }}
	okResult := store.EvaluateSCTSet(okPolicy, []SCTEntry{NewSCTEntry(makeSCT(t, log, nearLeaf), nearLeaf)})
	if okResult.AcceptedCount != 1 {
		t.Fatalf("SCT within skew should be accepted: %v", okResult.Alerts)
	}
}

func TestEvaluateSCTSetUnknownLog(t *testing.T) {
	log := mustECDSALog(t, "operator-a")
	store, err := NewLogStore(log.info)
	if err != nil {
		t.Fatal(err)
	}
	now := time.Unix(1_700_000_100, 0)
	ts := uint64(now.Add(-time.Minute).UnixMilli())
	leaf := fixedLeaf(ts)

	otherKey, err := ecdsa.GenerateKey(elliptic.P256(), rand.Reader)
	if err != nil {
		t.Fatal(err)
	}
	otherID := sha256.Sum256(mustSPKI(t, otherKey.Public()))
	sct := makeSCT(t, log, leaf)
	sct.LogID = otherID

	policy := Policy{MinDistinctOperators: 1, Now: func() time.Time { return now }}
	result := store.EvaluateSCTSet(policy, []SCTEntry{NewSCTEntry(sct, leaf)})
	if !hasAlert(result.Alerts, AlertUnknownLog) {
		t.Fatalf("missing unknown-log alert: %v", result.Alerts)
	}
}

func hasAlert(alerts []Alert, code AlertCode) bool {
	for _, a := range alerts {
		if a.Code == code {
			return true
		}
	}
	return false
}

// ---- Split-view monitor ----

func signedSTH(t *testing.T, log *testLog, size uint64, root [HashSize]byte, ts uint64) *SignedTreeHead {
	t.Helper()
	sth := &SignedTreeHead{
		Version:        SCTVersionV1,
		Timestamp:      ts,
		TreeSize:       size,
		SHA256RootHash: root,
	}
	sth.TreeHeadSignature = log.signInput(t, sth.treeHashInput())
	return sth
}

func TestMonitorAcceptsConsistentGrowth(t *testing.T) {
	log := mustECDSALog(t, "operator-a")
	store, err := NewLogStore(log.info)
	if err != nil {
		t.Fatal(err)
	}
	leaves := makeLeaves(20)
	monitor, err := NewMonitor(store, log.info.LogID, nil)
	if err != nil {
		t.Fatal(err)
	}

	root8 := hashArray(refMTH(leaves[:8]))
	sth8 := signedSTH(t, log, 8, root8, 1000)
	if err := monitor.Observe(STHObservation{STH: sth8, VerifySignature: true}); err != nil {
		t.Fatalf("first observe: %v", err)
	}

	root20 := hashArray(refMTH(leaves[:20]))
	proof := refConsistencyProof(leaves, 8, 20)
	sth20 := signedSTH(t, log, 20, root20, 2000)
	if err := monitor.Observe(STHObservation{STH: sth20, ConsistencyProof: proof, VerifySignature: true}); err != nil {
		t.Fatalf("consistent growth: %v", err)
	}
	if monitor.Last().TreeSize != 20 {
		t.Fatal("monitor did not advance to the new STH")
	}
	if len(monitor.Alerts()) != 0 {
		t.Fatalf("unexpected alerts: %v", monitor.Alerts())
	}
}

func TestMonitorDetectsSplitView(t *testing.T) {
	log := mustECDSALog(t, "operator-a")
	store, err := NewLogStore(log.info)
	if err != nil {
		t.Fatal(err)
	}
	leaves := makeLeaves(16)

	var raised []Alert
	monitor, err := NewMonitor(store, log.info.LogID, func(a Alert) { raised = append(raised, a) })
	if err != nil {
		t.Fatal(err)
	}

	root4 := hashArray(refMTH(leaves[:4]))
	sth4 := signedSTH(t, log, 4, root4, 1000)
	if err := monitor.Observe(STHObservation{STH: sth4}); err != nil {
		t.Fatal(err)
	}

	// 1. Tree size shrinks.
	smaller := signedSTH(t, log, 3, hashArray(refMTH(leaves[:3])), 2000)
	if err := monitor.Observe(STHObservation{STH: smaller}); err == nil {
		t.Fatal("expected split-view error on shrinking tree size")
	}

	// 2. Equal size advertising two different roots.
	forkRoot := hashArray(refMTH(append(append([][]byte{}, leaves[:3]...), []byte("forked-leaf"))))
	conflict := signedSTH(t, log, 4, forkRoot, 3000)
	if err := monitor.Observe(STHObservation{STH: conflict}); err == nil {
		t.Fatal("expected split-view error on conflicting equal-size roots")
	}

	// 3. Growth with an invalid consistency proof (rewritten history).
	tampered := make([][]byte, len(leaves))
	copy(tampered, leaves)
	tampered[0] = []byte("rewritten-history")
	evilRoot16 := hashArray(refMTH(tampered[:16]))
	evilProof := refConsistencyProof(tampered, 4, 16)
	evilSTH := signedSTH(t, log, 16, evilRoot16, 4000)
	if err := monitor.Observe(STHObservation{STH: evilSTH, ConsistencyProof: evilProof}); err == nil {
		t.Fatal("expected split-view error when history was rewritten")
	}

	for _, want := range []AlertCode{AlertSplitViewDetected} {
		found := false
		for _, a := range raised {
			if a.Code == want {
				found = true
			}
		}
		if !found {
			t.Fatalf("missing critical alert %s, got %v", want, raised)
		}
	}
	if len(raised) != 3 {
		t.Fatalf("expected 3 split-view alerts, got %d: %v", len(raised), raised)
	}
}

func TestMonitorRejectsBadSTHSignature(t *testing.T) {
	log := mustECDSALog(t, "operator-a")
	store, err := NewLogStore(log.info)
	if err != nil {
		t.Fatal(err)
	}
	monitor, err := NewMonitor(store, log.info.LogID, nil)
	if err != nil {
		t.Fatal(err)
	}
	root := sha256.Sum256([]byte("root"))
	sth := signedSTH(t, log, 1, root, 1000)
	sth.TreeHeadSignature.Signature = flipByte(sth.TreeHeadSignature.Signature)
	if err := monitor.Observe(STHObservation{STH: sth, VerifySignature: true}); err == nil {
		t.Fatal("bad STH signature must be rejected")
	}
}

func TestMonitorEdgeCases(t *testing.T) {
	log := mustECDSALog(t, "operator-a")
	store, err := NewLogStore(log.info)
	if err != nil {
		t.Fatal(err)
	}
	var unknown [32]byte
	if _, err := NewMonitor(store, unknown, nil); err != ErrUnknownLog {
		t.Fatalf("unknown monitor log: got %v", err)
	}

	monitor, err := NewMonitor(store, log.info.LogID, nil)
	if err != nil {
		t.Fatal(err)
	}
	if err := monitor.Observe(STHObservation{STH: nil}); err == nil {
		t.Fatal("nil STH must be rejected")
	}

	leaves := makeLeaves(10)
	root2 := hashArray(refMTH(leaves[:2]))
	first := signedSTH(t, log, 2, root2, 1000)
	if err := monitor.Observe(STHObservation{STH: first}); err != nil {
		t.Fatal(err)
	}

	// Equal size, identical root, but with an unexpected non-empty proof.
	dup := signedSTH(t, log, 2, root2, 1100)
	if err := monitor.Observe(STHObservation{STH: dup, ConsistencyProof: [][]byte{make([]byte, HashSize)}}); err == nil {
		t.Fatal("equal-size STH with non-empty proof must fail")
	}

	// Growth but missing consistency proof.
	root10 := hashArray(refMTH(leaves[:10]))
	grown := signedSTH(t, log, 10, root10, 2000)
	if err := monitor.Observe(STHObservation{STH: grown}); err == nil {
		t.Fatal("growth without consistency proof must fail")
	}

	// Valid growth restores the monitor.
	proof := refConsistencyProof(leaves, 2, 10)
	if err := monitor.Observe(STHObservation{STH: grown, ConsistencyProof: proof}); err != nil {
		t.Fatalf("valid growth: %v", err)
	}
}

func hashArray(b []byte) [HashSize]byte {
	var out [HashSize]byte
	copy(out[:], b)
	return out
}

func mustSPKI(t *testing.T, key crypto.PublicKey) []byte {
	t.Helper()
	der, err := x509.MarshalPKIXPublicKey(key)
	if err != nil {
		t.Fatal(err)
	}
	return der
}
