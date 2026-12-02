package chm

import (
	"bytes"
	"testing"
)

func inspectCHM(t *testing.T, data []byte, policy ...ChmPolicy) *ChmReport {
	t.Helper()
	pol := DefaultPolicy()
	if len(policy) > 0 {
		pol = policy[0]
	}
	rep, err := InspectChm(data, pol)
	if err != nil {
		t.Fatalf("InspectChm returned error: %v", err)
	}
	if rep == nil {
		t.Fatal("InspectChm returned nil report")
	}
	return rep
}

func mustHaveCode(t *testing.T, rep *ChmReport, code FindingCode) {
	t.Helper()
	if !rep.HasCode(code) {
		codes := make([]string, 0, len(rep.Findings))
		for _, f := range rep.Findings {
			codes = append(codes, string(f.Code))
		}
		t.Fatalf("expected finding %s but report codes are %v", code, codes)
	}
}

func findFileInReport(rep *ChmReport, name string) *ChmFile {
	for i := range rep.Files {
		if rep.Files[i].Name == name {
			return &rep.Files[i]
		}
	}
	return nil
}

// TestValidSyntheticCHMIsClean builds the canonical legal ITSF v3 image and
// asserts the analyzer reports no structural or path anomalies.
func TestValidSyntheticCHMIsClean(t *testing.T) {
	img := buildValidCHM(t)
	rep := inspectCHM(t, img.data)

	if len(rep.Findings) != 0 {
		for _, f := range rep.Findings {
			t.Errorf("unexpected finding %s/%s at offset=%d chunk=%d path=%q: %s",
				f.Code, f.Severity, f.Offset, f.Chunk, f.Path, f.Message)
		}
	}
	if !rep.Clean || rep.Blocked || rep.Risk != Severity(0) {
		t.Fatalf("expected clean unblocked report, got clean=%v blocked=%v risk=%s",
			rep.Clean, rep.Blocked, rep.Risk)
	}
	if rep.InputSize != int64(len(img.data)) {
		t.Fatalf("InputSize=%d want %d", rep.InputSize, len(img.data))
	}
	if len(rep.Files) != 11 {
		t.Fatalf("parsed files=%d want 11", len(rep.Files))
	}
	if rep.Header == nil || rep.Header.ITSP == nil {
		t.Fatal("report missing header/ITSP")
	}
	itsp := rep.Header.ITSP
	if itsp.Version != 1 || itsp.HeaderLength != 84 || itsp.ChunkSize != 4096 ||
		itsp.Depth != 2 || itsp.NumChunks != 3 || itsp.RootIndexChunk != 0 ||
		itsp.FirstPmglChunk != 1 || itsp.LastPmglChunk != 2 {
		t.Fatalf("unexpected ITSP view: %+v", itsp)
	}
	if got := rep.Directory.PmglChain; len(got) != 2 || got[0] != 1 || got[1] != 2 {
		t.Fatalf("PMGL chain=%v want [1 2]", got)
	}
	if rep.Lzxc == nil || rep.Lzxc.WindowSize != 0x8000 || rep.Lzxc.ResetInterval != 0x8000 {
		t.Fatalf("unexpected LZXC view: %+v", rep.Lzxc)
	}
	if rep.ResetTable == nil || rep.ResetTable.Version != 2 ||
		rep.ResetTable.EntrySize != 8 || rep.ResetTable.TableOffset != 0x28 ||
		len(rep.ResetTable.Offsets) != 4 {
		t.Fatalf("unexpected ResetTable view: %+v", rep.ResetTable)
	}
	if f := findFileInReport(rep, "/index.html"); f == nil || f.Section != 0 {
		t.Fatalf("index.html not parsed as Section 0: %+v", f)
	}
	if f := findFileInReport(rep, "/topic/welcome.html"); f == nil || f.Section != 1 {
		t.Fatalf("welcome.html not parsed as Section 1: %+v", f)
	}

	// The zero-value policy must resolve to safe defaults and stay clean.
	repZero := inspectCHM(t, img.data, ChmPolicy{})
	if len(repZero.Findings) != 0 {
		for _, f := range repZero.Findings {
			t.Errorf("zero policy produced finding %s: %s", f.Code, f.Message)
		}
	}
}

// TestENCINTNonCanonicalLeading80 verifies rejection of the 0x80 leading
// zero-group obfuscation.
func TestENCINTNonCanonicalLeading80(t *testing.T) {
	badRecord := []byte{0x80, 0x00}
	chunk := buildDirectoryChunk(t, magicPMGL, 512, 0, -1, -1, [][]byte{badRecord})
	img := assembleCHM(t, assembleConfig{
		chunkSize: 512, density: 0, depth: 1, root: -1, first: 0, last: 0,
		chunks: [][]byte{chunk},
	})
	rep := inspectCHM(t, img.data)
	mustHaveCode(t, rep, CodeEncintNonCanonical)
}

// TestPMGLNextChunkCycle mutates a live leaf's next pointer to itself and
// asserts the cycle guard terminates and reports PMGL_CHAIN_CYCLE.
func TestPMGLNextChunkCycle(t *testing.T) {
	img := buildValidCHM(t)
	img.patchU32(img.chunkOff(1)+offChunkNext, 1)
	rep := inspectCHM(t, img.data)
	mustHaveCode(t, rep, CodePmglChainCycle)
}

// TestPMGLPrevLinkMismatch corrupts the backward link of the second leaf.
func TestPMGLPrevLinkMismatch(t *testing.T) {
	img := buildValidCHM(t)
	img.patchU32(img.chunkOff(2)+offChunkPrev, 0) // chunk 2 should point back to 1
	rep := inspectCHM(t, img.data)
	mustHaveCode(t, rep, CodePmglPrevLinkMismatch)
}

// TestSection0OverlapDoubleView builds two distinct paths whose Section 0
// byte intervals overlap (the classic double-view tampering).
func TestSection0OverlapDoubleView(t *testing.T) {
	indexPayload := bytes.Repeat([]byte("A"), 48)
	evilPayload := []byte("evil-script-payload-0123456789") // 30 bytes
	content := make([]byte, 48)
	copy(content, indexPayload)
	copy(content[12:], evilPayload) // [12,42) lies inside /index.html [0,48)

	records := [][]byte{
		pmglRecord("/index.html", 0, 0, uint64(len(indexPayload))),
		pmglRecord("/static/evil.js", 0, 12, uint64(len(evilPayload))),
	}
	chunk := buildDirectoryChunk(t, magicPMGL, 1024, 0, -1, -1, records)
	img := assembleCHM(t, assembleConfig{
		chunkSize: 1024, density: 0, depth: 1, root: -1, first: 0, last: 0,
		chunks: [][]byte{chunk}, content: content,
	})
	rep := inspectCHM(t, img.data)
	mustHaveCode(t, rep, CodeContentRangeOverlap)
	if findFileInReport(rep, "/index.html") == nil || findFileInReport(rep, "/static/evil.js") == nil {
		t.Fatal("both double-view paths must be recovered")
	}
	mustHaveCode(t, rep, CodePayloadRiskMark)
}

// TestSection1LogicalOverlap checks overlap detection in the decompressed
// Section 1 logical coordinate space.
func TestSection1LogicalOverlap(t *testing.T) {
	records := [][]byte{
		pmglRecord("/a.html", 1, 0, 100),
		pmglRecord("/b.html", 1, 50, 50),
	}
	chunk := buildDirectoryChunk(t, magicPMGL, 1024, 0, -1, -1, records)
	img := assembleCHM(t, assembleConfig{
		chunkSize: 1024, density: 0, depth: 1, root: -1, first: 0, last: 0,
		chunks: [][]byte{chunk},
	})
	rep := inspectCHM(t, img.data)
	mustHaveCode(t, rep, CodeContentRangeOverlap)
	for _, f := range rep.Findings {
		if f.Code == CodeContentRangeOverlap && f.Details != nil && f.Details["section"] == 1 {
			return
		}
	}
	t.Fatal("expected a Section 1 overlap finding with details.section=1")
}

// TestResetTableNonMonotonic patches a reset offset backwards.
func TestResetTableNonMonotonic(t *testing.T) {
	img := buildValidCHM(t)
	start, _ := img.streamAbs(pathResetTable)
	img.patchU64(start+rtHeaderSize+8*2, 10) // 0,12,24,40 -> 0,12,10,40
	rep := inspectCHM(t, img.data)
	mustHaveCode(t, rep, CodeResetOffsetNotMonotonic)
}

// TestResetTableOffsetOutOfBounds pushes a reset offset past the Content
// compressed stream boundary.
func TestResetTableOffsetOutOfBounds(t *testing.T) {
	img := buildValidCHM(t)
	start, _ := img.streamAbs(pathResetTable)
	img.patchU64(start+rtHeaderSize+8*3, 1000) // boundary is the 64-byte Content stream
	rep := inspectCHM(t, img.data)
	mustHaveCode(t, rep, CodeResetOffsetOutOfContent)
}

// TestResetTableHeaderFields tampers version and entry_size.
func TestResetTableHeaderFields(t *testing.T) {
	img := buildValidCHM(t)
	start, _ := img.streamAbs(pathResetTable)
	img.patchU32(start+offRTVersion, 1)
	rep := inspectCHM(t, img.data)
	mustHaveCode(t, rep, CodeResetVersionInvalid)

	img2 := buildValidCHM(t)
	start2, _ := img2.streamAbs(pathResetTable)
	img2.patchU32(start2+offRTEntrySize, 4)
	rep2 := inspectCHM(t, img2.data)
	mustHaveCode(t, rep2, CodeResetEntrySizeInvalid)
}

// TestInflationRatioExceeded inflates ResetTable.uncompressed_len.
func TestInflationRatioExceeded(t *testing.T) {
	img := buildValidCHM(t)
	start, _ := img.streamAbs(pathResetTable)
	img.patchU64(start+offRTUncompressed, 1<<40)
	rep := inspectCHM(t, img.data)
	mustHaveCode(t, rep, CodeInflationRatioExceeded)

	// A tight policy threshold also flags the otherwise-benign fixture ratio.
	repTight := inspectCHM(t, img.data, ChmPolicy{MaxInflationRatio: 1})
	mustHaveCode(t, repTight, CodeInflationRatioExceeded)
}

// TestLzxParamsInvalid tampers the LZXC window size to a non-power-of-two.
func TestLzxParamsInvalid(t *testing.T) {
	img := buildValidCHM(t)
	start, _ := img.streamAbs(pathControlData)
	img.patchU32(start+offLzxcWindowSize, 0x12345)
	rep := inspectCHM(t, img.data)
	mustHaveCode(t, rep, CodeLzxcParamsInvalid)
}

// TestItsfItspRegionOverlap declares Header Section 1 inside the 96-byte
// ITSF main header.
func TestItsfItspRegionOverlap(t *testing.T) {
	img := buildValidCHM(t)
	img.patchU64(offItsfHS1Offset, 16)
	rep := inspectCHM(t, img.data)
	mustHaveCode(t, rep, CodeHeaderRegionOverlap)
}

// TestOrphanHiddenPMGLInSlack places a complete PMGL block in the gap between
// the declared directory area and Content Section 0.
func TestOrphanHiddenPMGLInSlack(t *testing.T) {
	const cs = uint32(4096)
	indexPayload := []byte("visible public help page payload............")
	secretPayload := []byte("secret hidden stream tucked into directory slack")
	content := append(append([]byte{}, indexPayload...), secretPayload...)

	visibleChunk := buildDirectoryChunk(t, magicPMGL, cs, 2, -1, -1, [][]byte{
		pmglRecord("/index.html", 0, 0, uint64(len(indexPayload))),
	})
	hiddenChunk := buildDirectoryChunk(t, magicPMGL, cs, 2, -1, -1, [][]byte{
		pmglRecord("/secret/steal.html", 0, uint64(len(indexPayload)), uint64(len(secretPayload))),
	})
	img := assembleCHM(t, assembleConfig{
		chunkSize: cs, density: 2, depth: 1, root: -1, first: 0, last: 0,
		chunks:  [][]byte{visibleChunk},
		slack:   hiddenChunk,
		content: content,
	})
	rep := inspectCHM(t, img.data)
	mustHaveCode(t, rep, CodePmglOrphanHiddenBlock)
	if findFileInReport(rep, "/secret/steal.html") == nil {
		t.Fatal("entry of the slack-hidden PMGL block must be collected for analysis")
	}
}

// TestDetachedPMGLSlot is an extra slot present in num_chunks but absent from
// the first_pmgl chain.
func TestDetachedPMGLSlot(t *testing.T) {
	const cs = uint32(1024)
	chunk0 := buildDirectoryChunk(t, magicPMGL, cs, 0, -1, -1, [][]byte{
		pmglRecord("/visible.html", 0, 0, 10),
	})
	chunk1 := buildDirectoryChunk(t, magicPMGL, cs, 0, -1, -1, [][]byte{
		pmglRecord("/hidden-slot.html", 0, 0, 10),
	})
	img := assembleCHM(t, assembleConfig{
		chunkSize: cs, density: 0, depth: 1, root: -1, first: 0, last: 0,
		chunks:  [][]byte{chunk0, chunk1},
		content: bytes.Repeat([]byte("x"), 10),
	})
	rep := inspectCHM(t, img.data)
	mustHaveCode(t, rep, CodePmglOrphanHiddenBlock)
}

// TestPathTraversalSegment embeds ../ in an ordinary path.
func TestPathTraversalSegment(t *testing.T) {
	chunk := buildDirectoryChunk(t, magicPMGL, 512, 0, -1, -1, [][]byte{
		pmglRecord("/../evil.html", 0, 0, 16),
	})
	img := assembleCHM(t, assembleConfig{
		chunkSize: 512, density: 0, depth: 1, root: -1, first: 0, last: 0,
		chunks:  [][]byte{chunk},
		content: []byte("evil-payload-123"),
	})
	rep := inspectCHM(t, img.data)
	mustHaveCode(t, rep, CodePathTraversalSegment)
}

// TestCaseFoldPathConflict detects /Index.html vs /index.html override.
func TestCaseFoldPathConflict(t *testing.T) {
	chunk := buildDirectoryChunk(t, magicPMGL, 1024, 0, -1, -1, [][]byte{
		pmglRecord("/Index.html", 0, 0, 5),
		pmglRecord("/index.html", 0, 5, 5),
	})
	img := assembleCHM(t, assembleConfig{
		chunkSize: 1024, density: 0, depth: 1, root: -1, first: 0, last: 0,
		chunks:  [][]byte{chunk},
		content: []byte("0123456789"),
	})
	rep := inspectCHM(t, img.data)
	mustHaveCode(t, rep, CodePathCaseFoldConflict)
}

// TestPMGIKeyOrderViolation feeds an out-of-order PMGI key sequence.
func TestPMGIKeyOrderViolation(t *testing.T) {
	const cs = uint32(1024)
	leaf1 := buildDirectoryChunk(t, magicPMGL, cs, 0, -1, -1, [][]byte{
		pmglRecord("/a.html", 0, 0, 1),
	})
	leaf2 := buildDirectoryChunk(t, magicPMGL, cs, 0, -1, -1, [][]byte{
		pmglRecord("/z.html", 0, 0, 1),
	})
	badRoot := buildDirectoryChunk(t, magicPMGI, cs, 0, -1, -1, [][]byte{
		pmgiRecord("/z.html", 1),
		pmgiRecord("/a.html", 2),
	})
	img := assembleCHM(t, assembleConfig{
		chunkSize: cs, density: 0, depth: 2, root: 0, first: 1, last: 2,
		chunks:  [][]byte{badRoot, leaf1, leaf2},
		content: []byte("x"),
	})
	rep := inspectCHM(t, img.data)
	mustHaveCode(t, rep, CodePmgiKeyOrderViolation)
}

// TestPMGITargetOutOfRange makes a PMGI key point at an illegal chunk number.
func TestPMGITargetOutOfRange(t *testing.T) {
	const cs = uint32(1024)
	leaf := buildDirectoryChunk(t, magicPMGL, cs, 0, -1, -1, [][]byte{
		pmglRecord("/a.html", 0, 0, 1),
	})
	root := buildDirectoryChunk(t, magicPMGI, cs, 0, -1, -1, [][]byte{
		pmgiRecord("/a.html", 99),
	})
	img := assembleCHM(t, assembleConfig{
		chunkSize: cs, density: 0, depth: 2, root: 0, first: 1, last: 1,
		chunks:  [][]byte{root, leaf},
		content: []byte("x"),
	})
	rep := inspectCHM(t, img.data)
	mustHaveCode(t, rep, CodePmgiTargetInvalid)
}

// TestQuickRefOffsetOutOfBounds corrupts the trailing QuickRef uint16 table.
func TestQuickRefOffsetOutOfBounds(t *testing.T) {
	const cs = uint32(1024)
	chunk := buildDirectoryChunk(t, magicPMGL, cs, 0, -1, -1, [][]byte{
		pmglRecord("/q.html", 0, 0, 1),
	})
	// density 0, one record -> one checkpoint uint16 anchored at cs-2.
	qrPos := int(cs) - 2
	putU16(chunk, qrPos, 0xffff)
	img := assembleCHM(t, assembleConfig{
		chunkSize: cs, density: 0, depth: 1, root: -1, first: 0, last: 0,
		chunks: [][]byte{chunk},
	})
	rep := inspectCHM(t, img.data)
	mustHaveCode(t, rep, CodeQuickRefOutOfBounds)
}

// TestInspectEmptyAndGarbage guarantees malformed input yields a structured
// report instead of a Go error or panic.
func TestInspectEmptyAndGarbage(t *testing.T) {
	rep, err := InspectChm(nil, ChmPolicy{})
	if err != nil || rep == nil {
		t.Fatalf("nil input: rep=%v err=%v", rep, err)
	}
	mustHaveCode(t, rep, CodeItsfHeaderTruncated)

	garbage := bytes.Repeat([]byte("X"), itsfHeaderSize)
	rep2 := inspectCHM(t, garbage)
	mustHaveCode(t, rep2, CodeItsfMagicMismatch)
}

// TestHS0FileSizeMismatch flips the Header Section 0 file_size field.
func TestHS0FileSizeMismatch(t *testing.T) {
	img := buildValidCHM(t)
	img.patchU64(img.hs0Off+offHS0FileSize, uint64(len(img.data))+16)
	rep := inspectCHM(t, img.data)
	mustHaveCode(t, rep, CodeHS0FileSizeMismatch)
}

// TestITSPRegionOverflow shrinks the Content offset below the directory area.
func TestITSPDirectoryAreaOverflow(t *testing.T) {
	img := buildValidCHM(t)
	// content offset field lives at ITSF + 0x48; move it inside the
	// directory area so the 84 + num*cs invariant is violated.
	img.patchU64(offItsfContentOffset, uint64(img.chunkBase)+84)
	rep := inspectCHM(t, img.data)
	mustHaveCode(t, rep, CodeItspDirectoryAreaOverflow)
}
