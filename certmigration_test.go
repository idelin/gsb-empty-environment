package certmigration

import "testing"

const (
	serverAuth Purpose   = "serverAuth"
	oldSHA1    Algorithm = "sha1-rsa"
	newECDSA   Algorithm = "ecdsa-p256"
)

func TestCrossSigningCycleFindsPathAndVerifiesTruncation(t *testing.T) {
	spec := crossCycleSpec()
	spec.Edges = append(spec.Edges,
		Edge{Issuer: "cross-a", Subject: "cross-b", Algorithm: newECDSA},
		Edge{Issuer: "cross-b", Subject: "cross-a", Algorithm: newECDSA},
		Edge{Issuer: "root", Subject: "cross-a", Algorithm: newECDSA},
	)

	report, err := Evaluate(&spec, Options{})
	if err != nil {
		t.Fatalf("Evaluate returned error: %v", err)
	}
	if report.Status != StatusSuccess {
		t.Fatalf("status = %q, want success", report.Status)
	}
	if err := VerifyCoverage(&spec, report.Coverage); err != nil {
		t.Fatalf("VerifyCoverage failed: %v", err)
	}

	spec.Edges = append(spec.Edges[:1], spec.Edges[1:3]...)
	report, err = Evaluate(&spec, Options{})
	if err != nil || report.Status != StatusFailed || report.Failure.Reason != ReasonNoCompliantPath {
		t.Fatalf("expected no-path failure, got status=%q err=%v failure=%+v", report.Status, err, report.Failure)
	}
	if err := VerifyFailure(&spec, report.Failure); err != nil {
		t.Fatalf("VerifyFailure failed: %v", err)
	}
	if !hasRejectReason(report.Failure.TruncatedSet, RejectCertificateReused) {
		t.Fatal("truncation set does not record cycle certificate reuse")
	}
}

func TestSelfSignedAnchorRequiresAnActualPath(t *testing.T) {
	spec := MigrationSpec{
		Certificates: []Certificate{
			{ID: "leaf", KeyID: "leaf-key", Purposes: []Purpose{serverAuth}},
			{ID: "root", KeyID: "root-key", Purposes: []Purpose{serverAuth}},
		},
		Edges: []Edge{
			{Issuer: "root", Subject: "root", Algorithm: newECDSA},
		},
		AnchorGroups:      []AnchorGroup{{ID: "root-group", Anchors: []CertificateID{"root"}}},
		InitialAlgorithms: []Algorithm{newECDSA},
		Targets:           []Target{{ID: "service", Leaf: "leaf", Purpose: serverAuth}},
		ClientPolicy:      ClientPolicy{AllowedMasks: []FeatureMask{0}},
	}

	report, err := Evaluate(&spec, Options{})
	if err != nil || report.Status != StatusFailed || report.Failure.Reason != ReasonNoCompliantPath {
		t.Fatalf("expected no-path failure, got status=%q err=%v failure=%+v", report.Status, err, report.Failure)
	}
	if err := VerifyFailure(&spec, report.Failure); err != nil {
		t.Fatalf("VerifyFailure failed: %v", err)
	}

	spec.Edges = append(spec.Edges, Edge{Issuer: "root", Subject: "leaf", Algorithm: newECDSA})
	report, err = Evaluate(&spec, Options{})
	if err != nil || report.Status != StatusSuccess {
		t.Fatalf("expected success after adding root-to-leaf edge, got status=%q err=%v", report.Status, err)
	}
	if err := VerifyCoverage(&spec, report.Coverage); err != nil {
		t.Fatalf("VerifyCoverage failed: %v", err)
	}
}

func TestBannedKeyCannotBecomeTrustedUnderAnotherCertificateNumber(t *testing.T) {
	spec := bannedKeySpec("ban-root-2")
	report, err := Evaluate(&spec, Options{})
	if err != nil || report.Status != StatusFailed || report.Failure.Reason != ReasonBannedAnchor {
		t.Fatalf("expected banned anchor failure, got status=%q err=%v failure=%+v", report.Status, err, report.Failure)
	}
	if report.Failure.StateIndex != 1 {
		t.Fatalf("banned anchor state index = %d, want replacement prefix 1", report.Failure.StateIndex)
	}
	if err := VerifyFailure(&spec, report.Failure); err != nil {
		t.Fatalf("VerifyFailure failed: %v", err)
	}

	allowed := bannedKeySpec("new-root")
	report, err = Evaluate(&allowed, Options{})
	if err != nil {
		t.Fatalf("Evaluate returned error: %v", err)
	}
	if report.Status != StatusSuccess {
		t.Fatalf("status = %q, want success", report.Status)
	}
	if err := VerifyCoverage(&allowed, report.Coverage); err != nil {
		t.Fatalf("VerifyCoverage failed: %v", err)
	}
}

func TestMutuallyExclusiveClientsUseDifferentAvailablePaths(t *testing.T) {
	spec := MigrationSpec{
		Certificates: []Certificate{
			{ID: "leaf", KeyID: "leaf-key", Purposes: []Purpose{serverAuth}},
			{ID: "intermediate", KeyID: "intermediate-key", Purposes: []Purpose{serverAuth}},
			{ID: "root-a", KeyID: "root-a-key", Purposes: []Purpose{serverAuth}},
			{ID: "root-b", KeyID: "root-b-key", Purposes: []Purpose{serverAuth}},
		},
		Edges: []Edge{
			{Issuer: "intermediate", Subject: "leaf", Algorithm: newECDSA},
			{Issuer: "root-a", Subject: "intermediate", Algorithm: newECDSA},
			{Issuer: "root-b", Subject: "intermediate", Algorithm: newECDSA},
		},
		AnchorGroups: []AnchorGroup{
			{ID: "group-a", Anchors: []CertificateID{"root-a"}, RequiredFeatures: 1},
			{ID: "group-b", Anchors: []CertificateID{"root-b"}, ForbiddenFeatures: 1},
		},
		InitialAlgorithms: []Algorithm{newECDSA},
		Targets:           []Target{{ID: "service", Leaf: "leaf", Purpose: serverAuth}},
		ClientPolicy:      ClientPolicy{AllowedMasks: []FeatureMask{0, 1}},
	}

	report, err := Evaluate(&spec, Options{})
	if err != nil {
		t.Fatalf("Evaluate returned error: %v", err)
	}
	if report.Status != StatusSuccess {
		t.Fatalf("status = %q, want success", report.Status)
	}
	if err := VerifyCoverage(&spec, report.Coverage); err != nil {
		t.Fatalf("VerifyCoverage failed: %v", err)
	}
	if len(report.Coverage.Targets[0].Entries) != 2 {
		t.Fatalf("compressed path entries = %d, want 2", len(report.Coverage.Targets[0].Entries))
	}
}

func TestSameAnchorCertificateCanBeGatedByDifferentGroups(t *testing.T) {
	spec := oldAlgorithmRetirementSpec()
	spec.Edges = append(spec.Edges, Edge{Issuer: "root", Subject: "leaf", Algorithm: newECDSA})
	spec.ClientPolicy.AllowedMasks = []FeatureMask{0, 1}
	spec.AnchorGroups = []AnchorGroup{
		{ID: "base", Anchors: []CertificateID{"root"}},
		{ID: "feature-copy", Anchors: []CertificateID{"root"}, RequiredFeatures: 1},
	}

	report, err := Evaluate(&spec, Options{})
	if err != nil {
		t.Fatalf("Evaluate returned error: %v", err)
	}
	if report.Status != StatusSuccess {
		t.Fatalf("status = %q, want success", report.Status)
	}
	if err := VerifyCoverage(&spec, report.Coverage); err != nil {
		t.Fatalf("VerifyCoverage failed: %v", err)
	}
	if len(report.Coverage.Targets[0].Entries) != 1 {
		t.Fatalf("path entries = %d, want one equivalent path", len(report.Coverage.Targets[0].Entries))
	}
}

func TestEndpointFailsExactlyWhenOldAlgorithmRetires(t *testing.T) {
	spec := oldAlgorithmRetirementSpec()
	report, err := Evaluate(&spec, Options{})
	if err != nil || report.Status != StatusFailed {
		t.Fatalf("expected failure, got status=%q err=%v", report.Status, err)
	}
	if report.Failure.StateIndex != 1 || report.Failure.Client != 0 {
		t.Fatalf("failure prefix = state %d client %#x, want state 1 client 0", report.Failure.StateIndex, report.Failure.Client)
	}
	if err := VerifyFailure(&spec, report.Failure); err != nil {
		t.Fatalf("VerifyFailure failed: %v", err)
	}
	if !hasRejectReason(report.Failure.TruncatedSet, RejectAlgorithmRetired) {
		t.Fatal("truncation set does not record algorithm retirement")
	}

	spec.Edges = append(spec.Edges, Edge{Issuer: "root", Subject: "leaf", Algorithm: newECDSA})
	report, err = Evaluate(&spec, Options{})
	if err != nil {
		t.Fatalf("Evaluate returned error: %v", err)
	}
	if report.Status != StatusSuccess {
		t.Fatalf("status = %q, want success", report.Status)
	}
	if err := VerifyCoverage(&spec, report.Coverage); err != nil {
		t.Fatalf("VerifyCoverage failed: %v", err)
	}
}

func TestPurposeConstraintRejectsOverbroadIntermediate(t *testing.T) {
	spec := oldAlgorithmRetirementSpec()
	spec.Updates = nil
	spec.Edges[0].Algorithm = newECDSA
	spec.Certificates = append(spec.Certificates, Certificate{
		ID:       "restricted-intermediate",
		KeyID:    "restricted-key",
		Purposes: []Purpose{"codeSigning"},
	})
	spec.Edges = []Edge{
		{Issuer: "restricted-intermediate", Subject: "leaf", Algorithm: newECDSA},
		{Issuer: "root", Subject: "restricted-intermediate", Algorithm: newECDSA},
	}

	report, err := Evaluate(&spec, Options{})
	if err != nil || report.Status != StatusFailed || report.Failure.Reason != ReasonNoCompliantPath {
		t.Fatalf("expected no-path failure, got status=%q err=%v failure=%+v", report.Status, err, report.Failure)
	}
	if err := VerifyFailure(&spec, report.Failure); err != nil {
		t.Fatalf("VerifyFailure failed: %v", err)
	}
	if !hasRejectReason(report.Failure.TruncatedSet, RejectPurpose) {
		t.Fatal("truncation set does not record purpose rejection")
	}
}

func TestReleaseOrderingRequiresDependencyBeforeRetirement(t *testing.T) {
	spec := oldAlgorithmRetirementSpec()
	spec.Updates = append(spec.Updates, Update{ID: "add-ecdsa-edge", DependsOn: []UpdateID{"retire-sha1"}})

	report, err := Evaluate(&spec, Options{})
	if err != nil || report.Status != StatusFailed {
		t.Fatalf("expected failure, got status=%q err=%v", report.Status, err)
	}
	if report.Failure.State != ReleaseState(1) {
		t.Fatalf("shortest failure state = %#x, want only retirement bit", report.Failure.State)
	}

	spec.Edges = append(spec.Edges, Edge{Issuer: "root", Subject: "leaf", Algorithm: newECDSA})
	report, err = Evaluate(&spec, Options{})
	if err != nil {
		t.Fatalf("Evaluate returned error: %v", err)
	}
	if report.Status != StatusSuccess {
		t.Fatalf("status = %q, want success", report.Status)
	}
	if len(report.States) != 3 {
		t.Fatalf("reachable states = %d, want 3", len(report.States))
	}
	if err := VerifyCoverage(&spec, report.Coverage); err != nil {
		t.Fatalf("VerifyCoverage failed: %v", err)
	}
}

func TestExplicitBudgetExhaustion(t *testing.T) {
	spec := oldAlgorithmRetirementSpec()
	spec.Edges = append(spec.Edges, Edge{Issuer: "root", Subject: "leaf", Algorithm: newECDSA})

	report, err := Evaluate(&spec, Options{Budget: Budget{MaxTransitions: 1}})
	if err == nil || report.Status != StatusBudgetExceeded {
		t.Fatalf("expected budget exhaustion, got status=%q err=%v", report.Status, err)
	}
	if report.Transitions != 2 {
		t.Fatalf("transitions = %d, want 2", report.Transitions)
	}
}

func TestSmallExhaustiveStateClientPathComparison(t *testing.T) {
	spec := oldAlgorithmRetirementSpec()
	spec.Edges = append(spec.Edges, Edge{Issuer: "root", Subject: "leaf", Algorithm: newECDSA})
	spec.ClientPolicy.AllowedMasks = []FeatureMask{0, 1, 2, 3}
	spec.Edges[0].RequiredFeatures = 1

	report, err := Evaluate(&spec, Options{})
	if err != nil {
		t.Fatalf("Evaluate returned error: %v", err)
	}
	if report.Status != StatusSuccess {
		t.Fatalf("status = %q, want success", report.Status)
	}
	if err := VerifyCoverage(&spec, report.Coverage); err != nil {
		t.Fatalf("VerifyCoverage failed: %v", err)
	}

	ev := newEvaluator(&spec)
	target := spec.Targets[0]
	for stateIndex, state := range report.States {
		for clientIndex, client := range report.Clients {
			path, _ := findCompliantPath(ev, target, state, client, ev.activeAnchors(state, client), ev.algorithmsState[state])
			pairIndex := uint32(stateIndex*len(report.Clients) + clientIndex)
			entry := entryForPair(report.Coverage.Targets[0].Entries, pairIndex)
			if entry == nil {
				t.Fatalf("pair %d missing from compressed coverage", pairIndex)
			}
			if pathKey(path) != pathKey(entry.Path) {
				t.Fatalf("pair %d path mismatch", pairIndex)
			}
		}
	}
}

func TestVerifiersRejectTamperedArtifacts(t *testing.T) {
	spec := oldAlgorithmRetirementSpec()
	spec.Edges = append(spec.Edges, Edge{Issuer: "root", Subject: "leaf", Algorithm: newECDSA})

	report, err := Evaluate(&spec, Options{})
	if err != nil || report.Status != StatusSuccess {
		t.Fatalf("expected success, got status=%q err=%v", report.Status, err)
	}
	tampered := *report.Coverage
	tampered.Targets[0].Entries[0].Path[0].Algorithm = oldSHA1
	if err := VerifyCoverage(&spec, &tampered); err == nil {
		t.Fatal("tampered coverage certificate was accepted")
	}

	failingSpec := oldAlgorithmRetirementSpec()
	failure, err := Evaluate(&failingSpec, Options{})
	if err != nil || failure.Status != StatusFailed {
		t.Fatalf("expected failure, got status=%q err=%v", failure.Status, err)
	}
	tamperedProof := *failure.Failure
	tamperedSet := *failure.Failure.TruncatedSet
	tamperedSet.Nodes = append(tamperedSet.Nodes, TruncationNode{
		Index:       uint32(len(tamperedSet.Nodes)),
		Parent:      0,
		Certificate: "root",
	})
	tamperedProof.TruncatedSet = &tamperedSet
	if err := VerifyFailure(&failingSpec, &tamperedProof); err == nil {
		t.Fatal("tampered truncation set was accepted")
	}
}

func TestValidationAcceptsFullFeatureMaskAndRejectsInconsistentMask(t *testing.T) {
	spec := oldAlgorithmRetirementSpec()
	spec.Edges = append(spec.Edges, Edge{Issuer: "root", Subject: "leaf", Algorithm: newECDSA})
	spec.ClientPolicy.AllowedMasks = []FeatureMask{FeatureMask(1<<MaxFeatures - 1)}
	report, err := Evaluate(&spec, Options{})
	if err != nil || report.Status != StatusSuccess {
		t.Fatalf("full 16-bit mask should be legal, got status=%q err=%v", report.Status, err)
	}

	spec = oldAlgorithmRetirementSpec()
	spec.ClientPolicy.AllowedMasks = []FeatureMask{1}
	spec.ClientPolicy.RequiredFeatures = 2
	if _, err := Evaluate(&spec, Options{}); err == nil {
		t.Fatal("client mask inconsistent with required features was accepted")
	}
}

func TestValidationRejectsUpdateLimitAndSelfDependency(t *testing.T) {
	spec := oldAlgorithmRetirementSpec()
	for i := 0; i < MaxUpdates; i++ {
		spec.Updates = append(spec.Updates, Update{ID: UpdateID(string(rune('a' + i)))})
	}
	if _, err := Evaluate(&spec, Options{}); err == nil {
		t.Fatal("more than 16 updates were accepted")
	}

	spec = oldAlgorithmRetirementSpec()
	spec.Updates[0].DependsOn = []UpdateID{spec.Updates[0].ID}
	if _, err := Evaluate(&spec, Options{}); err == nil {
		t.Fatal("self-dependent update was accepted")
	}
}

func crossCycleSpec() MigrationSpec {
	return MigrationSpec{
		Certificates: []Certificate{
			{ID: "leaf", KeyID: "leaf-key", Purposes: []Purpose{serverAuth}},
			{ID: "cross-a", KeyID: "cross-a-key", Purposes: []Purpose{serverAuth}},
			{ID: "cross-b", KeyID: "cross-b-key", Purposes: []Purpose{serverAuth}},
			{ID: "root", KeyID: "root-key", Purposes: []Purpose{serverAuth}},
		},
		Edges: []Edge{
			{Issuer: "cross-b", Subject: "leaf", Algorithm: newECDSA},
		},
		AnchorGroups:      []AnchorGroup{{ID: "roots", Anchors: []CertificateID{"root"}}},
		InitialAlgorithms: []Algorithm{newECDSA},
		Targets:           []Target{{ID: "service", Leaf: "leaf", Purpose: serverAuth}},
		ClientPolicy:      ClientPolicy{AllowedMasks: []FeatureMask{0}},
	}
}

func bannedKeySpec(replacement CertificateID) MigrationSpec {
	keyID := KeyID("shared-banned-key")
	if replacement == "new-root" {
		keyID = "new-key"
	}
	return MigrationSpec{
		Certificates: []Certificate{
			{ID: "leaf", KeyID: "leaf-key", Purposes: []Purpose{serverAuth}},
			{ID: "old-root", KeyID: "old-key", Purposes: []Purpose{serverAuth}},
			{ID: replacement, KeyID: keyID, Purposes: []Purpose{serverAuth}},
		},
		Edges: []Edge{
			{Issuer: replacement, Subject: "leaf", Algorithm: newECDSA},
			{Issuer: "old-root", Subject: "leaf", Algorithm: newECDSA},
		},
		AnchorGroups: []AnchorGroup{
			{ID: "old", Anchors: []CertificateID{"old-root"}, RetiredBy: "rotate"},
			{ID: "replacement", Anchors: []CertificateID{replacement}, IntroducedBy: "rotate"},
		},
		Updates:           []Update{{ID: "rotate"}},
		InitialAlgorithms: []Algorithm{newECDSA},
		BannedKeys:        []KeyID{"shared-banned-key"},
		Targets:           []Target{{ID: "service", Leaf: "leaf", Purpose: serverAuth}},
		ClientPolicy:      ClientPolicy{AllowedMasks: []FeatureMask{0}},
	}
}

func oldAlgorithmRetirementSpec() MigrationSpec {
	return MigrationSpec{
		Certificates: []Certificate{
			{ID: "leaf", KeyID: "leaf-key", Purposes: []Purpose{serverAuth}},
			{ID: "root", KeyID: "root-key", Purposes: []Purpose{serverAuth}},
		},
		Edges: []Edge{
			{Issuer: "root", Subject: "leaf", Algorithm: oldSHA1},
		},
		AnchorGroups:      []AnchorGroup{{ID: "root-group", Anchors: []CertificateID{"root"}}},
		Updates:           []Update{{ID: "retire-sha1", RetireAlgorithms: []Algorithm{oldSHA1}}},
		InitialAlgorithms: []Algorithm{oldSHA1, newECDSA},
		Targets:           []Target{{ID: "service", Leaf: "leaf", Purpose: serverAuth}},
		ClientPolicy:      ClientPolicy{AllowedMasks: []FeatureMask{0}},
	}
}

func hasRejectReason(set *TruncationSet, reason RejectReason) bool {
	if set == nil {
		return false
	}
	for _, node := range set.Nodes {
		if node.TerminalReason == reason {
			return true
		}
		for _, rejected := range node.RejectedEdges {
			if rejected.Reason == reason {
				return true
			}
		}
	}
	return false
}

func entryForPair(entries []CoverageEntry, pair uint32) *CoverageEntry {
	for i := range entries {
		for _, pairRange := range entries[i].PairRanges {
			if pair >= pairRange.First && pair <= pairRange.Last {
				return &entries[i]
			}
		}
	}
	return nil
}
