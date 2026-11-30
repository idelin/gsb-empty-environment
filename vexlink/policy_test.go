package vexlink

import "testing"

func singleConfigEvidence(t *testing.T, keys testKeys) (*Evidence, ObjectID, byte) {
	t.Helper()
	b := newFixtureBuilder(keys)
	app := id("go", 0x61, 0x10)
	pluginVuln := id("go", 0x62, 0x10)

	b.summary(0x20, ObjectSummary{
		ObjectID: app,
		Defines:  []SymbolDef{strongDef("main")},
		Refs:     []Reference{condRef("Plugin", "cgo")},
	})
	b.summary(0x21, ObjectSummary{ObjectID: pluginVuln, Defines: []SymbolDef{strongDef("Plugin")}})
	b.archive(ArchiveManifest{ArchiveID: "lib", Members: []ArchiveMember{
		member(0x20, app), member(0x21, pluginVuln),
	}})

	in := b.evidence(LinkManifest{
		ManifestID:     "m7",
		Entries:        []EntryRef{{Name: "main", Kind: RefDirect}},
		Groups:         []ArchiveGroup{{ArchiveID: "lib"}},
		ConfigDigests:  []Hex{{0xC1}, {0xC2}},
		AllowedDigests: []Hex{{0xC1}, {0xC2}},
		MarkedObjects:  []ObjectID{pluginVuln},
	})
	b.config(CandidateConfig{Digest: Hex{0xC1}, Name: "nocgo", Tags: []string{"linux"}})
	b.config(CandidateConfig{Digest: Hex{0xC2}, Name: "cgo", Tags: []string{"linux", "cgo"}})
	return in, pluginVuln, 0x21
}

// TestConditionalReferenceConsistency verifies the same archive yields
// different extraction closures when the condition flips, and that one
// affected configuration prevents an overall not_affected claim.
func TestConditionalReferenceConsistency(t *testing.T) {
	keys := newTestKeys(t)
	in, pluginVuln, _ := singleConfigEvidence(t, keys)

	cert, report := buildAndVerify(t, keys, in)
	if cert.TopVerdict != VerdictAffected || report.Accepted {
		t.Fatalf("conditional cgo configuration must make artifact affected, got %s", cert.TopVerdict)
	}

	nocgo := findResult(cert, 0xC1)
	cgo := findResult(cert, 0xC2)
	if nocgo.Verdict != VerdictNotAffected {
		t.Fatalf("inactive conditional ref should be not_affected, got %s", nocgo.Verdict)
	}
	if cgo.Verdict != VerdictAffected {
		t.Fatalf("active conditional ref should be affected, got %s", cgo.Verdict)
	}
	if len(nocgo.ConditionTrace) != 1 || nocgo.ConditionTrace[0].Active {
		t.Fatal("expected one inactive condition trace")
	}
	if !cgo.ConditionTrace[0].Active {
		t.Fatal("expected active condition trace")
	}
	for _, obj := range cgo.ExtractedObjects {
		if obj.Key() == pluginVuln.Key() {
			return
		}
	}
	t.Fatal("cgo configuration must extract the conditional plugin object")
}

// TestMissingSignedEvidenceIsUnknown proves an allowed linkable configuration
// with a missing object summary is unknown rather than treated as unreachable.
func TestMissingSignedEvidenceIsUnknown(t *testing.T) {
	keys := newTestKeys(t)
	in, _, memberDigest := singleConfigEvidence(t, keys)

	// Drop the summary required once the cgo condition activates extraction.
	delete(in.Summaries, hexKey(Hex{memberDigest}))

	env, cert, err := BuildCertificate(in, keys.vex.ID, keys.vex.Private)
	if err != nil {
		t.Fatal(err)
	}
	cgo := findResult(cert, 0xC2)
	if cgo.Verdict != VerdictUnknown {
		t.Fatalf("missing signed summary must be unknown, got %s", cgo.Verdict)
	}
	if cert.TopVerdict != VerdictUnknown {
		t.Fatalf("top verdict must stay unknown, got %s", cert.TopVerdict)
	}
	report, err := VerifyCertificate(env, in)
	if err != nil {
		t.Fatal(err)
	}
	if report.Accepted {
		t.Fatal("unknown evidence must never be accepted")
	}
}

// TestMissingSignedConfigIsUnknown covers a candidate referenced by the link
// manifest whose signed configuration statement is absent.
func TestMissingSignedConfigIsUnknown(t *testing.T) {
	keys := newTestKeys(t)
	in, _, _ := singleConfigEvidence(t, keys)
	delete(in.Configs, hexKey(Hex{0xC2}))

	_, cert, err := BuildCertificate(in, keys.vex.ID, keys.vex.Private)
	if err != nil {
		t.Fatal(err)
	}
	cgo := findResult(cert, 0xC2)
	if cgo.Verdict != VerdictUnknown {
		t.Fatalf("missing config statement must be unknown, got %s", cgo.Verdict)
	}
}

// TestSharedMemberAcrossConfigs extracts the same member digest in two
// configurations and requires the certificate to document shared evidence.
func TestSharedMemberAcrossConfigs(t *testing.T) {
	keys := newTestKeys(t)
	b := newFixtureBuilder(keys)
	shared := id("go", 0x71, 0x10)
	appA := id("go", 0x72, 0x10)
	appB := id("go", 0x73, 0x11)

	b.summary(0x30, ObjectSummary{ObjectID: shared, Defines: []SymbolDef{strongDef("Shared")}})
	b.summary(0x31, ObjectSummary{ObjectID: appA, Defines: []SymbolDef{strongDef("mainA")}, Refs: []Reference{direct("Shared")}})
	b.summary(0x32, ObjectSummary{ObjectID: appB, Defines: []SymbolDef{strongDef("mainB")}, Refs: []Reference{direct("Shared")}})
	b.archive(ArchiveManifest{ArchiveID: "lib", Members: []ArchiveMember{
		member(0x31, appA), member(0x32, appB), member(0x30, shared),
	}})

	in := b.evidence(LinkManifest{
		ManifestID:     "m8",
		Entries:        []EntryRef{{Name: "mainA", Kind: RefDirect}, {Name: "mainB", Kind: RefDirect}},
		Groups:         []ArchiveGroup{{ArchiveID: "lib"}},
		ConfigDigests:  []Hex{{0xC1}, {0xC2}},
		AllowedDigests: []Hex{{0xC1}, {0xC2}},
	})
	b.config(CandidateConfig{Digest: Hex{0xC1}, Name: "amd64", Tags: []string{"amd64"}})
	b.config(CandidateConfig{Digest: Hex{0xC2}, Name: "arm64", Tags: []string{"arm64"}})

	cert, report := buildAndVerify(t, keys, in)
	if !report.Accepted {
		t.Fatalf("shared clean evidence should accept: %+v", report.Errors)
	}
	found := false
	for _, sharedMember := range cert.SharedMembers {
		if sharedMember.MemberDigest.Equal(Hex{0x30}) && len(sharedMember.UsedByConfig) == 2 {
			found = true
		}
	}
	if !found {
		t.Fatal("certificate must document shared member evidence across configs")
	}
}

// TestTamperedCertificateRejected mutates a signed certificate and requires
// independent verification to reject it.
func TestTamperedCertificateRejected(t *testing.T) {
	keys := newTestKeys(t)
	in, _, _ := singleConfigEvidence(t, keys)
	env, _, err := BuildCertificate(in, keys.vex.ID, keys.vex.Private)
	if err != nil {
		t.Fatal(err)
	}
	tampered := env
	tampered.Signature = append(Hex(nil), env.Signature...)
	tampered.Signature[0] ^= 0xFF
	if _, err := VerifyCertificate(tampered, in); err == nil {
		t.Fatal("tampered certificate signature must fail verification")
	}
}

// TestDisallowedConfigIsReported marks a configuration outside the deployer
// allow-list; it must not count as an accepted deployment.
func TestDisallowedConfigIsReported(t *testing.T) {
	keys := newTestKeys(t)
	b := newFixtureBuilder(keys)
	app := id("go", 0x81, 0x10)
	b.summary(0x40, ObjectSummary{ObjectID: app, Defines: []SymbolDef{strongDef("main")}})
	b.archive(ArchiveManifest{ArchiveID: "lib", Members: []ArchiveMember{member(0x40, app)}})
	link := LinkManifest{
		ManifestID:    "m9",
		Entries:       []EntryRef{{Name: "main", Kind: RefDirect}},
		Groups:        []ArchiveGroup{{ArchiveID: "lib"}},
		ConfigDigests: []Hex{{0xC1}},
	}
	in := b.evidence(link)
	b.config(CandidateConfig{Digest: Hex{0xC1}, Name: "linux", Tags: []string{"linux"}})

	_, cert, err := BuildCertificate(in, keys.vex.ID, keys.vex.Private)
	if err != nil {
		t.Fatal(err)
	}
	result := findResult(cert, 0xC1)
	if result.Allowed || result.Verdict != VerdictDisallowed {
		t.Fatalf("disallowed config should be reported, got allowed=%v verdict=%s",
			result.Allowed, result.Verdict)
	}
	if cert.TopVerdict != VerdictUnknown {
		t.Fatal("artifact with no allowed config cannot be accepted as not_affected")
	}
}

// TestUnresolvedStrongIsNotLinkable ensures an unresolved strong root is
// classified as a link failure rather than a clean unreachable result.
func TestUnresolvedStrongIsNotLinkable(t *testing.T) {
	keys := newTestKeys(t)
	b := newFixtureBuilder(keys)
	app := id("go", 0x91, 0x10)
	b.summary(0x50, ObjectSummary{ObjectID: app, Defines: []SymbolDef{strongDef("main")}, Refs: []Reference{direct("Missing")}})
	b.archive(ArchiveManifest{ArchiveID: "lib", Members: []ArchiveMember{member(0x50, app)}})
	in := b.evidence(LinkManifest{
		ManifestID:     "m10",
		Entries:        []EntryRef{{Name: "main", Kind: RefDirect}},
		Groups:         []ArchiveGroup{{ArchiveID: "lib"}},
		ConfigDigests:  []Hex{{0xC1}},
		AllowedDigests: []Hex{{0xC1}},
	})
	b.config(CandidateConfig{Digest: Hex{0xC1}, Name: "linux", Tags: []string{"linux"}})

	_, cert, err := BuildCertificate(in, keys.vex.ID, keys.vex.Private)
	if err != nil {
		t.Fatal(err)
	}
	result := findResult(cert, 0xC1)
	if result.Verdict != VerdictNotLinkable {
		t.Fatalf("expected not_linkable, got %s", result.Verdict)
	}
}
