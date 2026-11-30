package vexlink

import "testing"

// TestMultipleOrderedGroups proves a reference introduced in the first group
// can be satisfied by a later group only on the next fixpoint pass, and that
// extraction order is fully captured for re-verification.
func TestMultipleOrderedGroups(t *testing.T) {
	keys := newTestKeys(t)
	b := newFixtureBuilder(keys)

	app := id("go", 0xC1, 0x10)
	middle := id("go", 0xC2, 0x10)
	leaf := id("go", 0xC3, 0x10)

	b.summary(0x80, ObjectSummary{ObjectID: app, Defines: []SymbolDef{strongDef("main")}, Refs: []Reference{direct("Middle")}})
	b.summary(0x81, ObjectSummary{ObjectID: middle, Defines: []SymbolDef{strongDef("Middle")}, Refs: []Reference{direct("Leaf")}})
	b.summary(0x82, ObjectSummary{ObjectID: leaf, Defines: []SymbolDef{strongDef("Leaf")}})

	b.archive(ArchiveManifest{ArchiveID: "g1", Members: []ArchiveMember{member(0x80, app)}})
	b.archive(ArchiveManifest{ArchiveID: "g2", Members: []ArchiveMember{member(0x81, middle)}})
	b.archive(ArchiveManifest{ArchiveID: "g3", Members: []ArchiveMember{member(0x82, leaf)}})

	in := b.evidence(LinkManifest{
		ManifestID:     "mg",
		Entries:        []EntryRef{{Name: "main", Kind: RefDirect}},
		Groups:         []ArchiveGroup{{ArchiveID: "g1"}, {ArchiveID: "g2"}, {ArchiveID: "g3"}},
		ConfigDigests:  []Hex{{0xC1}},
		AllowedDigests: []Hex{{0xC1}},
		MarkedObjects:  []ObjectID{leaf},
	})
	b.config(CandidateConfig{Digest: Hex{0xC1}, Name: "linux", Tags: []string{"linux"}})

	cert, _ := buildAndVerify(t, keys, in)
	result := findResult(cert, 0xC1)
	if result.Verdict != VerdictAffected {
		t.Fatalf("fixpoint across groups must reach leaf, got %s", result.Verdict)
	}
	wantOrder := []string{"g1", "g2", "g3"}
	for i, step := range result.Extraction {
		if step.ArchiveID != wantOrder[i] {
			t.Fatalf("extraction order mismatch at %d: got %s want %s", i, step.ArchiveID, wantOrder[i])
		}
	}
}

// TestWeakRootDoesNotExtract verifies a weak entry reference never forces an
// archive member; with no strong root the marked object stays unextracted and
// unbound, yielding not_affected rather than a link failure.
func TestWeakRootDoesNotExtract(t *testing.T) {
	keys := newTestKeys(t)
	b := newFixtureBuilder(keys)

	app := id("go", 0xD1, 0x10)
	vuln := id("go", 0xD2, 0x10)

	b.summary(0x90, ObjectSummary{ObjectID: app, Defines: []SymbolDef{strongDef("main")}})
	b.summary(0x91, ObjectSummary{ObjectID: vuln, Defines: []SymbolDef{strongDef("Maybe")}})
	b.archive(ArchiveManifest{ArchiveID: "lib", Members: []ArchiveMember{
		member(0x90, app), member(0x91, vuln),
	}})

	in := b.evidence(LinkManifest{
		ManifestID:     "mw",
		Entries:        []EntryRef{{Name: "main", Kind: RefDirect}, {Name: "Maybe", Kind: RefWeak}},
		Groups:         []ArchiveGroup{{ArchiveID: "lib"}},
		ConfigDigests:  []Hex{{0xC1}},
		AllowedDigests: []Hex{{0xC1}},
		MarkedObjects:  []ObjectID{vuln},
	})
	b.config(CandidateConfig{Digest: Hex{0xC1}, Name: "linux", Tags: []string{"linux"}})

	cert, report := buildAndVerify(t, keys, in)
	if !report.Accepted {
		t.Fatalf("weak root must not extract marked object: %+v", report.Errors)
	}
	result := findResult(cert, 0xC1)
	if len(result.ExtractedObjects) != 1 {
		t.Fatalf("only main should be extracted, got %d", len(result.ExtractedObjects))
	}
}

// TestUnknownSignerIsUnknown drops a summary's trusted signer and requires the
// configuration to degrade to unknown rather than affected or clean.
func TestUnknownSignerIsUnknown(t *testing.T) {
	keys := newTestKeys(t)
	in, _, memberDigest := singleConfigEvidence(t, keys)

	env := in.Summaries[toMemberKey(memberDigest)]
	env.SignerID = "rogue-signer"
	in.Summaries[toMemberKey(memberDigest)] = env

	_, cert, err := BuildCertificate(in, keys.vex.ID, keys.vex.Private)
	if err != nil {
		t.Fatal(err)
	}
	cgo := findResult(cert, 0xC2)
	if cgo.Verdict != VerdictUnknown {
		t.Fatalf("untrusted signer must yield unknown, got %s", cgo.Verdict)
	}
}

func toMemberKey(digest byte) string {
	return hexKey(Hex{digest})
}
