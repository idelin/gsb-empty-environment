package vexlink

import "testing"

// TestStrongDominatesWeakSelection verifies that when both a strong and a
// same-named weak provider are retained, the strong implementation uniquely
// binds the symbol and no alternative weak binding case is enumerated.
func TestStrongDominatesWeakSelection(t *testing.T) {
	keys := newTestKeys(t)
	b := newFixtureBuilder(keys)

	fixed := id("go", 0xA1, 0x20)
	vulnWeak := id("go", 0xA2, 0x20)
	appA := id("go", 0xA3, 0x20)
	appB := id("go", 0xA4, 0x20)

	b.summary(0x60, ObjectSummary{ObjectID: fixed, Defines: []SymbolDef{strongDef("Resolve"), strongDef("NeedFixed")}})
	b.summary(0x61, ObjectSummary{
		ObjectID: vulnWeak,
		Defines:  []SymbolDef{weakDef("Resolve"), strongDef("NeedWeak")},
	})
	b.summary(0x62, ObjectSummary{ObjectID: appA, Defines: []SymbolDef{strongDef("mainA")}, Refs: []Reference{direct("NeedFixed")}})
	b.summary(0x63, ObjectSummary{ObjectID: appB, Defines: []SymbolDef{strongDef("mainB")}, Refs: []Reference{direct("NeedWeak")}})
	b.archive(ArchiveManifest{ArchiveID: "lib", Members: []ArchiveMember{
		member(0x62, appA), member(0x63, appB), member(0x60, fixed), member(0x61, vulnWeak),
	}})

	in := b.evidence(LinkManifest{
		ManifestID:     "m11",
		Entries:        []EntryRef{{Name: "mainA", Kind: RefDirect}, {Name: "mainB", Kind: RefDirect}},
		Groups:         []ArchiveGroup{{ArchiveID: "lib"}},
		ConfigDigests:  []Hex{{0xC1}},
		AllowedDigests: []Hex{{0xC1}},
		MarkedObjects:  []ObjectID{vulnWeak},
	})
	b.config(CandidateConfig{Digest: Hex{0xC1}, Name: "linux", Tags: []string{"linux"}})

	cert, _ := buildAndVerify(t, keys, in)
	result := findResult(cert, 0xC1)
	if len(result.BindingCases) != 1 {
		t.Fatalf("strong must collapse to a single binding case, got %d", len(result.BindingCases))
	}
	if got := result.BindingCases[0].SymbolProviders["Resolve"]; got != fixed.Key() {
		t.Fatalf("expected strong fixed provider, got %s", got)
	}
	if _, ok := result.BindingCases[0].WeakSelections["Resolve"]; ok {
		t.Fatal("strong provider must suppress any weak selection for Resolve")
	}
}

// TestSingleProviderGroupIsBound verifies a non-contended choose-one group
// still contributes its symbols to the binding and reachability graph.
func TestSingleProviderGroupIsBound(t *testing.T) {
	keys := newTestKeys(t)
	b := newFixtureBuilder(keys)

	groupObj := id("go", 0xB1, 0x20)
	app := id("go", 0xB2, 0x20)

	b.summary(0x70, ObjectSummary{ObjectID: groupObj, Defines: []SymbolDef{
		groupDef("Open", "grp"), groupDef("Close", "grp"),
	}})
	b.summary(0x71, ObjectSummary{
		ObjectID: app,
		Defines:  []SymbolDef{strongDef("main")},
		Refs:     []Reference{direct("Open")},
	})
	b.archive(ArchiveManifest{ArchiveID: "lib", Members: []ArchiveMember{
		member(0x71, app), member(0x70, groupObj),
	}})

	in := b.evidence(LinkManifest{
		ManifestID:     "m12",
		Entries:        []EntryRef{{Name: "main", Kind: RefDirect}},
		Groups:         []ArchiveGroup{{ArchiveID: "lib"}},
		ConfigDigests:  []Hex{{0xC1}},
		AllowedDigests: []Hex{{0xC1}},
		MarkedObjects:  []ObjectID{groupObj},
	})
	b.config(CandidateConfig{Digest: Hex{0xC1}, Name: "linux", Tags: []string{"linux"}})

	cert, _ := buildAndVerify(t, keys, in)
	result := findResult(cert, 0xC1)
	if result.Verdict != VerdictAffected {
		t.Fatalf("single-provider group must still be reachable, got %s", result.Verdict)
	}
	if result.BindingCases[0].SymbolProviders["Close"] != groupObj.Key() {
		t.Fatal("group symbol Close must be bound even without contention")
	}
}

func TestConditionEvaluator(t *testing.T) {
	cases := []struct {
		expr string
		tags []string
		want bool
	}{
		{"linux && cgo", []string{"linux", "cgo"}, true},
		{"linux && cgo", []string{"linux"}, false},
		{"!race || amd64", []string{"arm64", "race"}, false},
		{"!race || amd64", []string{"arm64"}, true},
		{"!race || amd64", []string{"amd64"}, true},
		{"(linux || darwin) && cgo", []string{"darwin", "cgo"}, true},
		{"", []string{}, true},
		{"unknown", []string{"other"}, false},
	}
	for _, tc := range cases {
		got, err := ConditionActive(tc.expr, tc.tags)
		if err != nil {
			t.Fatalf("condition %q: %v", tc.expr, err)
		}
		if got != tc.want {
			t.Fatalf("condition %q tags %v: got %v want %v", tc.expr, tc.tags, got, tc.want)
		}
	}
}
