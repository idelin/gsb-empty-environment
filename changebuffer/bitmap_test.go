package changebuffer

import "testing"

func TestClassifyFreeBoundaries(t *testing.T) {
	// cap=800 is divisible by 8, 4 and 2, giving exact integer boundaries.
	const cap = 800
	cases := []struct {
		free int
		want WaterLevel
	}{
		{0, WaterCritical},
		{1, WaterCritical},
		{99, WaterCritical}, // 99*8=792 < 800
		{100, WaterLow},     // 100*8=800 == cap -> not critical
		{199, WaterLow},     // 199*4=796 < 800
		{200, WaterMedium},  // 200*4=800 == cap -> not low
		{399, WaterMedium},  // 399*2=798 < 800
		{400, WaterHigh},    // 400*2=800 == cap
		{800, WaterHigh},
	}
	for _, tc := range cases {
		if got := ClassifyFree(tc.free, cap); got != tc.want {
			t.Errorf("ClassifyFree(free=%d, cap=%d)=%s, want %s", tc.free, cap, got, tc.want)
		}
	}

	// Non-divisible capacity uses ceil boundaries via WaterBoundary.
	const cap2 = 256
	if b := WaterBoundary(cap2, WaterLow); b != 32 {
		t.Fatalf("Low boundary=%d want 32", b)
	}
	if b := WaterBoundary(cap2, WaterMedium); b != 64 {
		t.Fatalf("Medium boundary=%d want 64", b)
	}
	if b := WaterBoundary(cap2, WaterHigh); b != 128 {
		t.Fatalf("High boundary=%d want 128", b)
	}
	if ClassifyFree(31, cap2) != WaterCritical || ClassifyFree(32, cap2) != WaterLow {
		t.Fatal("critical/low boundary mismatch at 32")
	}
	if ClassifyFree(63, cap2) != WaterLow || ClassifyFree(64, cap2) != WaterMedium {
		t.Fatal("low/medium boundary mismatch at 64")
	}
	if ClassifyFree(127, cap2) != WaterMedium || ClassifyFree(128, cap2) != WaterHigh {
		t.Fatal("medium/high boundary mismatch at 128")
	}
}

func TestBitmapObservePage(t *testing.T) {
	bm := NewBitmap()
	p := &Page{Space: 7, ID: 42, Kind: PageLeaf, Capacity: 1000, Used: 900}
	bm.Observe(p)
	pk := PageKey{Space: 7, Page: 42}
	level, free, ok := bm.Get(pk)
	if !ok || free != 100 || level != WaterCritical {
		t.Fatalf("bitmap entry wrong: level=%s free=%d ok=%v", level, free, ok)
	}
	if bm.Count(WaterCritical) != 1 || bm.Len() != 1 {
		t.Fatalf("bitmap counts wrong: %+v len=%d", bm.Snapshot(), bm.Len())
	}
	// Internal pages are not tracked as leaf water entries.
	bm.Observe(&Page{Space: 7, ID: 43, Kind: PageInternal, Capacity: 1000})
	if bm.Len() != 1 {
		t.Fatalf("internal page must not be observed, len=%d", bm.Len())
	}
}

func TestFilterAdmissionRules(t *testing.T) {
	bm := NewBitmap()
	f := NewFilter(bm, DefaultFilterConfig())
	pk := PageKey{Space: 1, Page: 10}
	nonUnique := IndexSpec{SpaceID: 1}
	unique := IndexSpec{SpaceID: 1, Unique: true}
	op := &Op{Type: OpInsert, Size: 100}

	// Unknown page is treated conservatively but non-unique inserts with
	// required>0 and zero estimate are rejected for insufficient space.
	if d := f.Admit(nonUnique, pk, op, 0); d.Allowed || d.Reason != ReasonFreeSpaceInsufficient {
		t.Fatalf("unknown page decision=%+v", d)
	}

	// High tier with ample free space admits.
	bm.Set(pk, WaterHigh, 4096, 4096)
	if d := f.Admit(nonUnique, pk, op, 0); !d.Allowed || d.Reason != DecisionAdmitted {
		t.Fatalf("high page should admit: %+v", d)
	}

	// Pending buffered cost is subtracted from the estimate.
	d := f.Admit(nonUnique, pk, op, 3500) // est = 4096-3500 = 596 >= 100
	if !d.Allowed || d.EstimatedFree != 596 {
		t.Fatalf("pending accounting/admit wrong: %+v", d)
	}
	d = f.Admit(nonUnique, pk, op, 4000) // est = 96 < 100
	if d.Allowed || d.Reason != ReasonFreeSpaceInsufficient || d.EstimatedFree != 96 {
		t.Fatalf("pending overflow should reject: %+v", d)
	}
	if d := f.Admit(nonUnique, pk, op, 3996); !d.Allowed { // est = 100 == required
		t.Fatalf("exact-fit headroom should admit: %+v", d)
	}

	// Critical tier is a hard intercept even with a large exact free estimate
	// (the tier encodes the conservative water gate).
	bm.Set(pk, WaterCritical, 4096, 4096)
	if d := f.Admit(nonUnique, pk, op, 0); d.Allowed || d.Reason != ReasonSpaceCritical {
		t.Fatalf("critical page must be blocked: %+v", d)
	}

	// Low tier is not hard-blocked but exact estimate still gates.
	bm.Set(pk, WaterLow, 200, 4096)
	if d := f.Admit(nonUnique, pk, op, 0); !d.Allowed {
		t.Fatalf("low page with 200 free and 100 required should admit: %+v", d)
	}
	bm.Set(pk, WaterLow, 50, 4096)
	if d := f.Admit(nonUnique, pk, op, 0); d.Allowed || d.Reason != ReasonFreeSpaceInsufficient {
		t.Fatalf("low page with 50 free and 100 required must degrade: %+v", d)
	}

	// Unique indexes are always rejected regardless of water level.
	bm.Set(pk, WaterHigh, 4096, 4096)
	if d := f.Admit(unique, pk, op, 0); d.Allowed || d.Reason != ReasonUniqueIndex {
		t.Fatalf("unique index must never buffer: %+v", d)
	}

	// Delete-Mark costs no page space and is admitted on a non-critical page
	// even when the byte estimate is tight.
	mark := &Op{Type: OpDeleteMark}
	bm.Set(pk, WaterLow, 10, 4096)
	if d := f.Admit(nonUnique, pk, mark, 1000); !d.Allowed {
		t.Fatalf("delete-mark needs no free bytes: %+v", d)
	}
}

func TestFilterCustomBlockLevel(t *testing.T) {
	bm := NewBitmap()
	f := NewFilter(bm, FilterConfig{BlockLevel: WaterLow})
	pk := PageKey{Space: 1, Page: 1}
	bm.Set(pk, WaterLow, 1000, 4096)
	op := &Op{Type: OpInsert, Size: 10}
	if d := f.Admit(IndexSpec{}, pk, op, 0); d.Allowed || d.Reason != ReasonSpaceCritical {
		t.Fatalf("custom block level Low should reject Low pages: %+v", d)
	}
	bm.Set(pk, WaterMedium, 1000, 4096)
	if d := f.Admit(IndexSpec{}, pk, op, 0); !d.Allowed {
		t.Fatalf("Medium page should pass custom gate: %+v", d)
	}
}
