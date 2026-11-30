package vexlink

import "testing"

// TestWeakReplacedByStrong checks that a same-named weak implementation is
// overridden by a strong one, so the vulnerable weak provider can never be
// selected even though the symbol name is identical.
func TestWeakReplacedByStrong(t *testing.T) {
	keys := newTestKeys(t)
	b := newFixtureBuilder(keys)

	fixed := id("go", 0x01, 0x10)
	vulnWeak := id("go", 0x02, 0x10)
	app := id("go", 0x03, 0x10)

	b.summary(0xA1, ObjectSummary{ObjectID: fixed, Defines: []SymbolDef{strongDef("Resolve")}})
	b.summary(0xA2, ObjectSummary{ObjectID: vulnWeak, Defines: []SymbolDef{weakDef("Resolve")}})
	b.summary(0xA3, ObjectSummary{ObjectID: app, Defines: []SymbolDef{strongDef("main")}, Refs: []Reference{direct("Resolve")}})
	b.archive(ArchiveManifest{ArchiveID: "lib", Members: []ArchiveMember{
		member(0xA3, app), member(0xA1, fixed), member(0xA2, vulnWeak),
	}})

	in := b.evidence(LinkManifest{
		ManifestID:     "m1",
		Entries:        []EntryRef{{Name: "main", Kind: RefDirect}},
		Groups:         []ArchiveGroup{{ArchiveID: "lib"}},
		ConfigDigests:  []Hex{{0xC1}},
		AllowedDigests: []Hex{{0xC1}},
		MarkedObjects:  []ObjectID{vulnWeak},
	})
	b.config(CandidateConfig{Digest: Hex{0xC1}, Name: "linux-arm64", Tags: []string{"linux", "arm64"}})

	cert, report := buildAndVerify(t, keys, in)
	if cert.TopVerdict != VerdictNotAffected || !report.Accepted {
		t.Fatalf("expected accepted not_affected, got %s", cert.TopVerdict)
	}
	result := findResult(cert, 0xC1)
	if len(result.BindingCases) != 1 {
		t.Fatalf("expected one forced binding, got %d", len(result.BindingCases))
	}
	if got := result.BindingCases[0].SymbolProviders["Resolve"]; got != fixed.Key() {
		t.Fatalf("Resolve must bind strong fixed object, got %s", got)
	}
}

// TestWeakEnumerationCanReachVuln flips the ordering so only weak providers
// exist; both legal weak bindings must be enumerated and the vulnerable one
// forces an affected verdict.
func TestWeakEnumerationCanReachVuln(t *testing.T) {
	keys := newTestKeys(t)
	b := newFixtureBuilder(keys)

	safe := id("go", 0x11, 0x10)
	vuln := id("go", 0x12, 0x10)
	appA := id("go", 0x13, 0x10)
	appB := id("go", 0x14, 0x10)

	b.summary(0xB1, ObjectSummary{ObjectID: safe, Defines: []SymbolDef{weakDef("Helper"), strongDef("NeedSafe")}})
	b.summary(0xB2, ObjectSummary{ObjectID: vuln, Defines: []SymbolDef{weakDef("Helper"), strongDef("NeedVuln")}})
	b.summary(0xB3, ObjectSummary{ObjectID: appA, Defines: []SymbolDef{strongDef("mainA")}, Refs: []Reference{direct("NeedSafe")}})
	b.summary(0xB4, ObjectSummary{ObjectID: appB, Defines: []SymbolDef{strongDef("mainB")}, Refs: []Reference{direct("NeedVuln")}})
	b.archive(ArchiveManifest{ArchiveID: "lib", Members: []ArchiveMember{
		member(0xB3, appA), member(0xB4, appB), member(0xB1, safe), member(0xB2, vuln),
	}})

	in := b.evidence(LinkManifest{
		ManifestID:     "m2",
		Entries:        []EntryRef{{Name: "mainA", Kind: RefDirect}, {Name: "mainB", Kind: RefDirect}},
		Groups:         []ArchiveGroup{{ArchiveID: "lib"}},
		ConfigDigests:  []Hex{{0xC1}},
		AllowedDigests: []Hex{{0xC1}},
		MarkedObjects:  []ObjectID{vuln},
	})
	b.config(CandidateConfig{Digest: Hex{0xC1}, Name: "linux-arm64", Tags: []string{"linux"}})

	cert, report := buildAndVerify(t, keys, in)
	if report.Accepted || cert.TopVerdict != VerdictAffected {
		t.Fatalf("expected affected, got %s accepted=%v", cert.TopVerdict, report.Accepted)
	}
	result := findResult(cert, 0xC1)
	if len(result.BindingCases) != 2 {
		t.Fatalf("expected both weak choices, got %d", len(result.BindingCases))
	}
	hit := 0
	for _, bc := range result.BindingCases {
		if bc.SymbolProviders["Helper"] == vuln.Key() && len(bc.ReachedMarked) == 1 {
			hit++
		}
	}
	if hit != 1 {
		t.Fatalf("expected exactly one vulnerable weak binding, got %d", hit)
	}
}

// TestComdatGroupAtomicSelection proves the choose-one group is selected as a
// whole: the two symbols always share a provider and favorable per-symbol
// mixing is not a binding case.
func TestComdatGroupAtomicSelection(t *testing.T) {
	keys := newTestKeys(t)
	b := newFixtureBuilder(keys)

	safeGroup := id("go", 0x21, 0x10)
	vulnGroup := id("go", 0x22, 0x10)
	app := id("go", 0x23, 0x10)

	b.summary(0xD1, ObjectSummary{ObjectID: safeGroup, Defines: []SymbolDef{
		groupDef("Open", "grp"), groupDef("Close", "grp"), strongDef("PickSafe"),
	}})
	b.summary(0xD2, ObjectSummary{ObjectID: vulnGroup, Defines: []SymbolDef{
		groupDef("Open", "grp"), groupDef("Close", "grp"), strongDef("PickVuln"),
	}})
	b.summary(0xD3, ObjectSummary{
		ObjectID: app,
		Defines:  []SymbolDef{strongDef("main")},
		Refs:     []Reference{direct("PickSafe"), direct("PickVuln")},
	})
	b.archive(ArchiveManifest{ArchiveID: "lib", Members: []ArchiveMember{
		member(0xD3, app), member(0xD1, safeGroup), member(0xD2, vulnGroup),
	}})

	in := b.evidence(LinkManifest{
		ManifestID:     "m3",
		Entries:        []EntryRef{{Name: "main", Kind: RefDirect}},
		Groups:         []ArchiveGroup{{ArchiveID: "lib"}},
		ConfigDigests:  []Hex{{0xC1}},
		AllowedDigests: []Hex{{0xC1}},
		MarkedObjects:  []ObjectID{vulnGroup},
	})
	b.config(CandidateConfig{Digest: Hex{0xC1}, Name: "linux-amd64", Tags: []string{"linux", "amd64"}})

	cert, report := buildAndVerify(t, keys, in)
	if cert.TopVerdict != VerdictAffected || report.Accepted {
		t.Fatalf("expected affected via vulnerable group choice, got %s", cert.TopVerdict)
	}
	result := findResult(cert, 0xC1)
	if len(result.BindingCases) != 2 {
		t.Fatalf("expected two whole-group choices, got %d", len(result.BindingCases))
	}
	for _, bc := range result.BindingCases {
		openProvider := bc.SymbolProviders["Open"]
		closeProvider := bc.SymbolProviders["Close"]
		if openProvider != closeProvider {
			t.Fatalf("group symbols split across providers: %s vs %s", openProvider, closeProvider)
		}
	}
}

// TestCircularReferenceIsReached keeps a mutually recursive pair that is
// pulled by the entry; the fixpoint must retain both and detect the marked id.
func TestCircularReferenceIsReached(t *testing.T) {
	keys := newTestKeys(t)
	b := newFixtureBuilder(keys)

	alpha := id("go", 0x31, 0x10)
	betaVuln := id("go", 0x32, 0x10)

	b.summary(0xE1, ObjectSummary{
		ObjectID: alpha,
		Defines:  []SymbolDef{strongDef("Alpha")},
		Refs:     []Reference{direct("Beta")},
	})
	b.summary(0xE2, ObjectSummary{
		ObjectID: betaVuln,
		Defines:  []SymbolDef{strongDef("Beta")},
		Refs:     []Reference{direct("Alpha")},
	})
	b.archive(ArchiveManifest{ArchiveID: "lib", Members: []ArchiveMember{
		member(0xE1, alpha), member(0xE2, betaVuln),
	}})

	in := b.evidence(LinkManifest{
		ManifestID:     "m4",
		Entries:        []EntryRef{{Name: "Alpha", Kind: RefDirect}},
		Groups:         []ArchiveGroup{{ArchiveID: "lib"}},
		ConfigDigests:  []Hex{{0xC1}},
		AllowedDigests: []Hex{{0xC1}},
		MarkedObjects:  []ObjectID{betaVuln},
	})
	b.config(CandidateConfig{Digest: Hex{0xC1}, Name: "linux", Tags: []string{"linux"}})

	cert, _ := buildAndVerify(t, keys, in)
	result := findResult(cert, 0xC1)
	if len(result.ExtractedObjects) != 2 {
		t.Fatalf("cycle should retain both objects, got %d", len(result.ExtractedObjects))
	}
	if result.Verdict != VerdictAffected {
		t.Fatalf("cycle reachable marked object expected affected, got %s", result.Verdict)
	}
}

// TestPresentDependencyUnreachable covers a dependency that exists in the
// archive and forms a cycle, but no entry route ever extracts it, so it is
// garbage and the marked identity cannot be reached.
func TestPresentDependencyUnreachable(t *testing.T) {
	keys := newTestKeys(t)
	b := newFixtureBuilder(keys)

	mainObj := id("go", 0x41, 0x10)
	leaf := id("go", 0x42, 0x10)
	isolatedVuln := id("go", 0x43, 0x10)

	b.summary(0xF1, ObjectSummary{ObjectID: mainObj, Defines: []SymbolDef{strongDef("main")}, Refs: []Reference{direct("Leaf")}})
	b.summary(0xF2, ObjectSummary{ObjectID: leaf, Defines: []SymbolDef{strongDef("Leaf")}})
	b.summary(0xF3, ObjectSummary{
		ObjectID: isolatedVuln,
		Defines:  []SymbolDef{strongDef("Orphan")},
		Refs:     []Reference{direct("Backref")},
	})
	b.summary(0xF4, ObjectSummary{ObjectID: id("go", 0x44, 0x10), Defines: []SymbolDef{strongDef("Backref")}, Refs: []Reference{direct("Orphan")}})
	b.archive(ArchiveManifest{ArchiveID: "lib", Members: []ArchiveMember{
		member(0xF1, mainObj), member(0xF2, leaf), member(0xF3, isolatedVuln),
		member(0xF4, id("go", 0x44, 0x10)),
	}})

	in := b.evidence(LinkManifest{
		ManifestID:     "m5",
		Entries:        []EntryRef{{Name: "main", Kind: RefDirect}},
		Groups:         []ArchiveGroup{{ArchiveID: "lib"}},
		ConfigDigests:  []Hex{{0xC1}},
		AllowedDigests: []Hex{{0xC1}},
		MarkedObjects:  []ObjectID{isolatedVuln},
	})
	b.config(CandidateConfig{Digest: Hex{0xC1}, Name: "linux", Tags: []string{"linux"}})

	cert, report := buildAndVerify(t, keys, in)
	if !report.Accepted || cert.TopVerdict != VerdictNotAffected {
		t.Fatalf("unreachable present dependency must be not_affected, got %s", cert.TopVerdict)
	}
	result := findResult(cert, 0xC1)
	for _, obj := range result.ExtractedObjects {
		if obj.Key() == isolatedVuln.Key() {
			t.Fatal("orphan vulnerable object must never be extracted")
		}
	}
}

// TestIndirectOnlyAtLinkTime ensures an indirect call is ignored before the
// owner is retained and followed once it is linked, exposing the marked id.
func TestIndirectOnlyAtLinkTime(t *testing.T) {
	keys := newTestKeys(t)
	b := newFixtureBuilder(keys)

	entry := id("go", 0x51, 0x10)
	driver := id("go", 0x52, 0x10)
	targetVuln := id("go", 0x53, 0x10)

	b.summary(0x10, ObjectSummary{ObjectID: entry, Defines: []SymbolDef{strongDef("main")}, Refs: []Reference{direct("Driver")}})
	b.summary(0x11, ObjectSummary{ObjectID: driver, Defines: []SymbolDef{strongDef("Driver")}, Refs: []Reference{indirect("Hook")}})
	b.summary(0x12, ObjectSummary{ObjectID: targetVuln, Defines: []SymbolDef{strongDef("Hook")}})
	b.archive(ArchiveManifest{ArchiveID: "lib", Members: []ArchiveMember{
		member(0x10, entry), member(0x11, driver), member(0x12, targetVuln),
	}})

	in := b.evidence(LinkManifest{
		ManifestID:     "m6",
		Entries:        []EntryRef{{Name: "main", Kind: RefDirect}},
		Groups:         []ArchiveGroup{{ArchiveID: "lib"}},
		ConfigDigests:  []Hex{{0xC1}},
		AllowedDigests: []Hex{{0xC1}},
		MarkedObjects:  []ObjectID{targetVuln},
	})
	b.config(CandidateConfig{Digest: Hex{0xC1}, Name: "linux", Tags: []string{"linux"}})

	cert, _ := buildAndVerify(t, keys, in)
	result := findResult(cert, 0xC1)
	if result.Verdict != VerdictAffected {
		t.Fatalf("link-time indirect call must reach marked object, got %s", result.Verdict)
	}
	if len(result.BindingCases[0].ReachedMarked) != 1 {
		t.Fatal("expected marked target in reachability set")
	}
}
