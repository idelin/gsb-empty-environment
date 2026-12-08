package recover_test

import (
	"bytes"
	"encoding/binary"
	"errors"
	"io"
	"math/rand"
	"os"
	"reflect"
	"testing"

	"formal.local/w09-2f5367618c"
)

// runOutput is the collected outcome of feeding one stream through a Machine.
type runOutput struct {
	records []recover.Record
	damages []recover.Damage
	stats   recover.Stats
}

// runFeed drives a Machine with the given chunk size. chunk == 1 means one
// Write per byte; any positive chunk feeds fixed-size slices.
func runFeed(t *testing.T, data []byte, chunk int, opts ...recover.Option) *runOutput {
	t.Helper()
	machine := recover.New(opts...)
	out := &runOutput{}
	machine.SetRecordHandler(func(record recover.Record) {
		owned := append([]byte(nil), record.Data...)
		out.records = append(out.records, recover.Record{
			Index:    record.Index,
			Data:     owned,
			Start:    record.Start,
			End:      record.End,
			Segments: record.Segments,
		})
	})
	machine.SetDamageHandler(func(damage recover.Damage) {
		out.damages = append(out.damages, damage)
	})

	switch {
	case chunk == 1:
		for i := 0; i < len(data); i++ {
			if _, err := machine.Write(data[i : i+1]); err != nil {
				t.Fatalf("byte Write at %d failed: %v", i, err)
			}
		}
	case chunk > 0:
		for off := 0; off < len(data); off += chunk {
			end := off + chunk
			if end > len(data) {
				end = len(data)
			}
			if _, err := machine.Write(data[off:end]); err != nil {
				t.Fatalf("Write at offset %d failed: %v", off, err)
			}
		}
	default:
		t.Fatalf("invalid chunk size %d", chunk)
	}
	out.stats = machine.Finish()
	return out
}

func assertSameOutput(t *testing.T, want, got *runOutput) {
	t.Helper()
	if !reflect.DeepEqual(got.records, want.records) {
		t.Fatalf("recovered records differ:\nwant: %#v\ngot:  %#v", want.records, got.records)
	}
	if !reflect.DeepEqual(got.damages, want.damages) {
		t.Fatalf("damage events differ:\nwant: %+v\ngot:  %+v", want.damages, got.damages)
	}
	if !reflect.DeepEqual(got.stats, want.stats) {
		t.Fatalf("counters differ:\nwant: %+v\ngot:  %+v", want.stats, got.stats)
	}
}

// assertEquivalentChunking proves that every tested chunking of the same byte
// stream (including one-byte feeding and 64 KiB blocks) produces exactly the
// same records, damage ranges and counters as the byte-wise baseline.
func assertEquivalentChunking(t *testing.T, data []byte, baseline *runOutput, opts ...recover.Option) {
	t.Helper()
	for _, chunk := range []int{2, 7, 31, 64, 257, 4096, 32767, 32768, 32769, 65535, 65536, 65537, 1 << 20} {
		got := runFeed(t, data, chunk, opts...)
		if !reflect.DeepEqual(got.records, baseline.records) {
			t.Fatalf("chunk %d: records differ", chunk)
		}
		if !reflect.DeepEqual(got.damages, baseline.damages) {
			t.Fatalf("chunk %d: damage events differ:\n%+v\nvs\n%+v", chunk, got.damages, baseline.damages)
		}
		if !reflect.DeepEqual(got.stats, baseline.stats) {
			t.Fatalf("chunk %d: stats differ:\n%+v\nvs\n%+v", chunk, got.stats, baseline.stats)
		}
	}
}

// testPage is a zero-initialized 32 KiB physical page with a placement
// cursor; unused bytes stay zero exactly like a freshly formatted page.
type testPage struct {
	buf []byte
	off int
}

func newTestPage() *testPage {
	return &testPage{buf: make([]byte, recover.PageSize)}
}

func (p *testPage) seek(offset int) *testPage {
	p.off = offset
	return p
}

func (p *testPage) segment(typ recover.SegmentType, payload []byte) int {
	start := p.off
	segment := recover.AppendSegment(nil, typ, payload, recover.DefaultChecksumMask)
	if start+len(segment) > recover.PageSize {
		panic("test segment does not fit in one physical page")
	}
	copy(p.buf[start:], segment)
	p.off = start + len(segment)
	return start
}

func (p *testPage) rawHeader(offset int, header [recover.HeaderSize]byte) {
	copy(p.buf[offset:offset+recover.HeaderSize], header[:])
	p.off = offset + recover.HeaderSize
}

func concatPages(pages ...*testPage) []byte {
	var stream []byte
	for _, page := range pages {
		stream = append(stream, page.buf...)
	}
	return stream
}

func assertRecordShape(t *testing.T, record recover.Record) {
	t.Helper()
	wantSpan := int64(record.Segments*recover.HeaderSize + len(record.Data))
	if got := record.End - record.Start; got != wantSpan {
		t.Fatalf("record span %d != headers+payload %d (start=%d end=%d segments=%d data=%d)",
			got, wantSpan, record.Start, record.End, record.Segments, len(record.Data))
	}
}

func TestStreamRoundTripAndChunkEquivalence(t *testing.T) {
	records := [][]byte{
		{},
		[]byte("hello-recovery"),
		bytes.Repeat([]byte("A"), recover.PageSize-recover.HeaderSize),   // one segment exactly fills a page
		bytes.Repeat([]byte("B"), recover.PageSize-recover.HeaderSize+1), // First fills page, Last has 1 byte
		bytes.Repeat([]byte("C"), 100_000),
		bytes.Repeat([]byte("D"), recover.DefaultMaxRecordBytes), // exactly the 128 KiB quota
	}

	var buffer bytes.Buffer
	writer := recover.NewStreamWriter(&buffer)
	for _, record := range records {
		if err := writer.WriteRecord(record); err != nil {
			t.Fatalf("WriteRecord: %v", err)
		}
	}
	if err := writer.Close(); err != nil {
		t.Fatalf("Close: %v", err)
	}
	stream := buffer.Bytes()
	if len(stream)%recover.PageSize != 0 {
		t.Fatalf("encoded stream is not page aligned: %d", len(stream))
	}

	baseline := runFeed(t, stream, 1)
	if baseline.stats.Damages != 0 {
		t.Fatalf("clean stream produced %d damages: %+v", baseline.stats.Damages, baseline.damages)
	}
	if len(baseline.records) != len(records) {
		t.Fatalf("recovered %d records, want %d", len(baseline.records), len(records))
	}
	for i, want := range records {
		got := baseline.records[i]
		if !bytes.Equal(got.Data, want) {
			t.Fatalf("record %d payload mismatch: got %d bytes want %d", i, len(got.Data), len(want))
		}
		assertRecordShape(t, got)
		if got.Index != uint64(i+1) {
			t.Fatalf("record %d index = %d", i, got.Index)
		}
	}

	// The headline guarantee: byte-wise feeding and 64 KiB block reads agree
	// on every record and every counter.
	block := runFeed(t, stream, 64<<10)
	assertSameOutput(t, baseline, block)
	assertEquivalentChunking(t, stream, baseline)
}

func TestOrphanSegmentsRealignAtNextPage(t *testing.T) {
	cases := []struct {
		name string
		typ  recover.SegmentType
		kind recover.DamageKind
	}{
		{"orphan-middle", recover.SegmentMiddle, recover.DamageOrphanMiddle},
		{"orphan-tail", recover.SegmentLast, recover.DamageOrphanTail},
	}

	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			faultPage := newTestPage()
			payload := []byte("orphan-payload-" + tc.name)
			orphanStart := faultPage.segment(tc.typ, payload) // at page offset 0
			orphanEnd := orphanStart + recover.HeaderSize + len(payload)

			goodPage := newTestPage()
			good := []byte("good-record-after-orphan")
			goodLocalStart := goodPage.segment(recover.SegmentSingle, good)

			stream := concatPages(faultPage, goodPage)
			baseline := runFeed(t, stream, 1)

			if baseline.stats.Damages != 1 {
				t.Fatalf("want exactly 1 damage, got %d: %+v", baseline.stats.Damages, baseline.damages)
			}
			damage := baseline.damages[0]
			if damage.Kind != tc.kind {
				t.Fatalf("kind = %s, want %s", damage.Kind, tc.kind)
			}
			if damage.Page != 0 || damage.Start != 0 || damage.End != int64(orphanEnd) {
				t.Fatalf("unexpected range: page=%d [%d,%d), want page=0 [%d,%d)",
					damage.Page, damage.Start, damage.End, 0, orphanEnd)
			}
			if damage.Offset != int64(orphanStart+recover.HeaderSize) {
				t.Fatalf("offset = %d, want %d (header end)", damage.Offset, orphanStart+recover.HeaderSize)
			}
			if damage.SkipEnd != recover.PageSize || damage.SkipStart != damage.Offset {
				t.Fatalf("resync interval [%d,%d), want [%d,%d)", damage.SkipStart, damage.SkipEnd, damage.Offset, recover.PageSize)
			}

			if len(baseline.records) != 1 {
				t.Fatalf("want 1 recovered record, got %d", len(baseline.records))
			}
			record := baseline.records[0]
			if !bytes.Equal(record.Data, good) {
				t.Fatalf("good payload = %q, want %q", record.Data, good)
			}
			wantStart := int64(recover.PageSize + goodLocalStart)
			if record.Start != wantStart {
				t.Fatalf("good record start = %d, want %d", record.Start, wantStart)
			}
			assertRecordShape(t, record)

			block := runFeed(t, stream, 64<<10)
			assertSameOutput(t, baseline, block)
			assertEquivalentChunking(t, stream, baseline)
		})
	}

	// An orphan reached immediately after a valid earlier segment in the same
	// page reports its true non-zero offset; the prior record is still emitted
	// and recovery resumes at the next page.
	faultPage := newTestPage()
	prior := []byte("prior-valid-record")
	faultPage.segment(recover.SegmentSingle, prior)
	priorEnd := faultPage.off
	orphanPayload := []byte("orphan-after-prior")
	orphanLocalStart := faultPage.segment(recover.SegmentMiddle, orphanPayload)
	if orphanLocalStart != priorEnd {
		t.Fatalf("orphan offset = %d, want framing position %d", orphanLocalStart, priorEnd)
	}
	orphanEnd := orphanLocalStart + recover.HeaderSize + len(orphanPayload)
	goodPage := newTestPage()
	good := []byte("good-after-offset-orphan")
	goodPage.segment(recover.SegmentSingle, good)
	stream := concatPages(faultPage, goodPage)

	out := runFeed(t, stream, 1)
	if len(out.damages) != 1 || out.damages[0].Kind != recover.DamageOrphanMiddle {
		t.Fatalf("want one orphan_middle, got %+v", out.damages)
	}
	damage := out.damages[0]
	if damage.Start != int64(orphanLocalStart) || damage.End != int64(orphanEnd) || damage.Page != 0 {
		t.Fatalf("offset orphan range wrong: %+v", damage)
	}
	if len(out.records) != 2 {
		t.Fatalf("want prior + next-page records, got %d: %+v", len(out.records), out.records)
	}
	if !bytes.Equal(out.records[0].Data, prior) || !bytes.Equal(out.records[1].Data, good) {
		t.Fatalf("records order/payload wrong: %+v", out.records)
	}
	assertEquivalentChunking(t, stream, out)
}

func TestLengthOutOfPageReportsRangeAndRealigns(t *testing.T) {
	makeBadHeader := func(length uint16) [recover.HeaderSize]byte {
		var header [recover.HeaderSize]byte
		binary.BigEndian.PutUint32(header[0:4], 0xDEADBEEF)
		binary.BigEndian.PutUint16(header[4:6], length)
		header[6] = byte(recover.SegmentFirst)
		return header
	}

	cases := []struct {
		name         string
		fillerLen    int    // payload of a valid Single placed before the bad header
		badOffset    int    // page offset of the bad header
		badLength    uint16 // declared payload length (within fragment cap)
		wantOffset   int64  // cursor after the bad header
		wantDeclared int64
	}{
		{
			name:         "long-payload-after-small-filler",
			fillerLen:    93, // filler segment = 100 bytes -> bad header at offset 100
			badOffset:    100,
			badLength:    32760,
			wantOffset:   107,
			wantDeclared: 100 + recover.HeaderSize + 32760,
		},
		{
			name:         "header-near-page-end",
			fillerLen:    32760 - recover.HeaderSize, // filler segment = 32760 (bad header offset)
			badOffset:    32760,
			badLength:    100,
			wantOffset:   32767,
			wantDeclared: 32760 + recover.HeaderSize + 100,
		},
	}

	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			faultPage := newTestPage()
			prior := bytes.Repeat([]byte("F"), tc.fillerLen)
			fillerStart := faultPage.segment(recover.SegmentSingle, prior)
			if fillerStart != 0 || faultPage.off != tc.badOffset {
				t.Fatalf("filler placement off=%d, want bad header at %d", faultPage.off, tc.badOffset)
			}
			faultPage.rawHeader(tc.badOffset, makeBadHeader(tc.badLength))

			goodPage := newTestPage()
			good := []byte("good-after-length-fault")
			goodPage.segment(recover.SegmentSingle, good)

			stream := concatPages(faultPage, goodPage)
			baseline := runFeed(t, stream, 1)

			if len(baseline.damages) != 1 || baseline.damages[0].Kind != recover.DamageLengthOutOfPage {
				t.Fatalf("want one length_out_of_page damage, got %+v", baseline.damages)
			}
			damage := baseline.damages[0]
			if damage.Start != int64(tc.badOffset) || damage.End != recover.PageSize || damage.Offset != tc.wantOffset {
				t.Fatalf("range/cursor = [%d,%d) offset=%d; want [%d,%d) offset=%d",
					damage.Start, damage.End, damage.Offset, tc.badOffset, recover.PageSize, tc.wantOffset)
			}
			if damage.DeclaredEnd != tc.wantDeclared {
				t.Fatalf("declared end = %d, want %d", damage.DeclaredEnd, tc.wantDeclared)
			}
			if damage.SkipEnd != recover.PageSize || damage.SkipStart != damage.Offset {
				t.Fatalf("resync [%d,%d), want start=%d end=%d", damage.SkipStart, damage.SkipEnd, damage.Offset, recover.PageSize)
			}
			if len(baseline.records) != 2 {
				t.Fatalf("want filler + next-page records, got %d: %+v", len(baseline.records), baseline.records)
			}
			if !bytes.Equal(baseline.records[0].Data, prior) {
				t.Fatalf("prior filler record mismatch")
			}
			if !bytes.Equal(baseline.records[1].Data, good) {
				t.Fatalf("next-page record not recovered: %+v", baseline.records[1])
			}
			assertEquivalentChunking(t, stream, baseline)
		})
	}
}

func TestChecksumFailureReportsRecordRangeAndRecovers(t *testing.T) {
	faultPage := newTestPage()
	payload := []byte("checksum-corrupt-payload")
	segmentStart := faultPage.segment(recover.SegmentSingle, payload)
	// Flip one payload byte after the 7-byte header.
	faultPage.buf[segmentStart+recover.HeaderSize+3] ^= 0xFF

	goodPage := newTestPage()
	good := []byte("recovered-after-checksum")
	goodPage.segment(recover.SegmentSingle, good)

	stream := concatPages(faultPage, goodPage)
	baseline := runFeed(t, stream, 1)

	if len(baseline.damages) != 1 || baseline.damages[0].Kind != recover.DamageChecksum {
		t.Fatalf("want one checksum_mismatch, got %+v", baseline.damages)
	}
	damage := baseline.damages[0]
	wantEnd := int64(segmentStart + recover.HeaderSize + len(payload))
	if damage.Start != int64(segmentStart) || damage.End != wantEnd || damage.Offset != wantEnd {
		t.Fatalf("checksum range = [%d,%d) offset=%d; want [%d,%d)",
			damage.Start, damage.End, damage.Offset, segmentStart, wantEnd)
	}
	if len(baseline.records) != 1 || !bytes.Equal(baseline.records[0].Data, good) {
		t.Fatalf("following record not recovered: %+v", baseline.records)
	}
	assertEquivalentChunking(t, stream, baseline)
}

func TestSequenceInterruptionAndValidCrossPageChain(t *testing.T) {
	// Interrupted sequence: First then another First with no Last.
	faultPage := newTestPage()
	firstPayload := []byte("first-chunk-data")
	firstStart := faultPage.segment(recover.SegmentFirst, firstPayload)
	strayPayload := []byte("stray-first")
	strayStart := faultPage.segment(recover.SegmentFirst, strayPayload)

	goodPage := newTestPage()
	good := []byte("good-after-sequence-break")
	goodPage.segment(recover.SegmentSingle, good)

	faultStream := concatPages(faultPage, goodPage)
	baseline := runFeed(t, faultStream, 1)
	if len(baseline.damages) != 1 || baseline.damages[0].Kind != recover.DamageSequence {
		t.Fatalf("want one sequence_interrupted, got %+v", baseline.damages)
	}
	damage := baseline.damages[0]
	if damage.Start != int64(firstStart) || damage.End != int64(strayStart) {
		t.Fatalf("interrupted record range = [%d,%d), want [%d,%d)",
			damage.Start, damage.End, firstStart, strayStart)
	}
	if damage.Offset != int64(strayStart+recover.HeaderSize) {
		t.Fatalf("offset = %d, want offending header end %d", damage.Offset, strayStart+recover.HeaderSize)
	}
	if len(baseline.records) != 1 || !bytes.Equal(baseline.records[0].Data, good) {
		t.Fatalf("next-page record not recovered")
	}
	assertEquivalentChunking(t, faultStream, baseline)

	// Valid chain: First + Middle + Last spanning three full pages.
	p0, p1, p2, p3 := newTestPage(), newTestPage(), newTestPage(), newTestPage()
	body := bytes.Repeat([]byte("Q"), 70_000)
	chunk0 := body[:recover.PageSize-recover.HeaderSize] // 32761, fills page 0
	chunk1 := body[32761 : 2*32761]                      // 32761, fills page 1
	chunk2 := body[2*32761:]                             // 4478, page 2
	p0.segment(recover.SegmentFirst, chunk0)
	p1.segment(recover.SegmentMiddle, chunk1)
	p2.segment(recover.SegmentLast, chunk2)
	chainGood := []byte("chain-followup")
	p3.segment(recover.SegmentSingle, chainGood)
	chainStream := concatPages(p0, p1, p2, p3)
	chain := runFeed(t, chainStream, 1)
	if chain.stats.Damages != 0 {
		t.Fatalf("valid chain produced damages: %+v", chain.damages)
	}
	if len(chain.records) != 2 {
		t.Fatalf("want chain record + follow-up, got %d", len(chain.records))
	}
	if !bytes.Equal(chain.records[0].Data, body) {
		t.Fatalf("chain reassembly length %d, want %d", len(chain.records[0].Data), len(body))
	}
	if chain.records[0].Segments != 3 {
		t.Fatalf("chain segments = %d, want 3", chain.records[0].Segments)
	}
	wantChainEnd := int64(2*recover.PageSize + recover.HeaderSize + len(chunk2))
	if chain.records[0].Start != 0 || chain.records[0].End != wantChainEnd {
		t.Fatalf("chain range = [%d,%d), want [0,%d)", chain.records[0].Start, chain.records[0].End, wantChainEnd)
	}
	if !bytes.Equal(chain.records[1].Data, chainGood) {
		t.Fatalf("follow-up record mismatch")
	}
	assertEquivalentChunking(t, chainStream, chain)
}

func TestZeroPaddingTailAcrossGaps(t *testing.T) {
	for _, gap := range []int{0, 1, 3, 6} {
		t.Run("gap", func(t *testing.T) {
			page := newTestPage()
			payloadLen := recover.PageSize - gap - recover.HeaderSize
			payload := bytes.Repeat([]byte("Z"), payloadLen)
			start := page.segment(recover.SegmentSingle, payload)
			if start != 0 || page.off != recover.PageSize-gap {
				t.Fatalf("placement off=%d, want %d", page.off, recover.PageSize-gap)
			}

			nextPage := newTestPage()
			good := []byte("after-zero-tail")
			nextPage.segment(recover.SegmentSingle, good)
			stream := concatPages(page, nextPage)

			baseline := runFeed(t, stream, 1)
			if baseline.stats.Damages != 0 {
				t.Fatalf("gap=%d produced damages: %+v", gap, baseline.damages)
			}
			if len(baseline.records) != 2 {
				t.Fatalf("gap=%d: want 2 records, got %d", gap, len(baseline.records))
			}
			if !bytes.Equal(baseline.records[0].Data, payload) {
				t.Fatalf("gap=%d: padded record payload mismatch", gap)
			}
			if !bytes.Equal(baseline.records[1].Data, good) {
				t.Fatalf("gap=%d: next-page record mismatch", gap)
			}
			assertEquivalentChunking(t, stream, baseline)
		})
	}
}

func TestRecordQuotaBoundaryAndConfiguredCap(t *testing.T) {
	// Exactly the default 128 KiB quota is accepted.
	exact := bytes.Repeat([]byte("E"), recover.DefaultMaxRecordBytes)
	var exactBuffer bytes.Buffer
	exactWriter := recover.NewStreamWriter(&exactBuffer)
	if err := exactWriter.WriteRecord(exact); err != nil {
		t.Fatal(err)
	}
	if err := exactWriter.Close(); err != nil {
		t.Fatal(err)
	}
	exactStream := exactBuffer.Bytes()
	exactOut := runFeed(t, exactStream, 1)
	if exactOut.stats.Damages != 0 || len(exactOut.records) != 1 || len(exactOut.records[0].Data) != recover.DefaultMaxRecordBytes {
		t.Fatalf("exact quota stream: damages=%+v records=%d", exactOut.damages, len(exactOut.records))
	}
	assertEquivalentChunking(t, exactStream, exactOut)

	// One byte beyond the default quota is rejected as a damage event and the
	// machine stays bounded; byte-wise and block feeding agree.
	over := bytes.Repeat([]byte("O"), recover.DefaultMaxRecordBytes+1)
	var overBuffer bytes.Buffer
	overWriter := recover.NewStreamWriter(&overBuffer)
	if err := overWriter.WriteRecord(over); err != nil {
		t.Fatal(err)
	}
	if err := overWriter.Close(); err != nil {
		t.Fatal(err)
	}
	overStream := overBuffer.Bytes()
	overByte := runFeed(t, overStream, 1)
	overBlock := runFeed(t, overStream, 64<<10)
	assertSameOutput(t, overByte, overBlock)
	if overByte.stats.Damages != 1 || overByte.damages[0].Kind != recover.DamageRecordTooLarge {
		t.Fatalf("over-quota stream: %+v", overByte.damages)
	}
	if len(overByte.records) != 0 {
		t.Fatalf("over-quota record must not be emitted")
	}
	if overByte.damages[0].Start != 0 || overByte.damages[0].SkipEnd != int64(5*recover.PageSize) {
		t.Fatalf("unexpected quota damage range: %+v", overByte.damages[0])
	}

	// A smaller controlled cap is honoured and recovery continues next page.
	faultPage := newTestPage()
	faultPage.segment(recover.SegmentSingle, bytes.Repeat([]byte("x"), 100))
	goodPage := newTestPage()
	good := []byte("small-cap-ok")
	goodPage.segment(recover.SegmentSingle, good)
	stream := concatPages(faultPage, goodPage)
	opts := []recover.Option{recover.WithMaxRecordBytes(64)}
	capped := runFeed(t, stream, 1, opts...)
	if len(capped.damages) != 1 || capped.damages[0].Kind != recover.DamageRecordTooLarge {
		t.Fatalf("custom cap: %+v", capped.damages)
	}
	if len(capped.records) != 1 || !bytes.Equal(capped.records[0].Data, good) {
		t.Fatalf("custom cap: next-page record not recovered: %+v", capped.records)
	}
	assertEquivalentChunking(t, stream, capped, opts...)
}

func TestUnknownHeaderTypeRecoversNextPage(t *testing.T) {
	faultPage := newTestPage()
	var header [recover.HeaderSize]byte
	header[6] = 0x7F // undefined segment type
	faultPage.rawHeader(0, header)

	goodPage := newTestPage()
	good := []byte("after-bad-header")
	goodPage.segment(recover.SegmentSingle, good)
	stream := concatPages(faultPage, goodPage)

	baseline := runFeed(t, stream, 1)
	if len(baseline.damages) != 1 || baseline.damages[0].Kind != recover.DamageBadHeader {
		t.Fatalf("want bad_header, got %+v", baseline.damages)
	}
	if baseline.damages[0].Start != 0 || baseline.damages[0].End != recover.HeaderSize {
		t.Fatalf("bad header range = [%d,%d)", baseline.damages[0].Start, baseline.damages[0].End)
	}
	if len(baseline.records) != 1 || !bytes.Equal(baseline.records[0].Data, good) {
		t.Fatalf("next-page record not recovered")
	}
	assertEquivalentChunking(t, stream, baseline)
}

func TestTruncatedStreamAtEnd(t *testing.T) {
	// A complete First segment filling page 0 followed by only 93 payload
	// bytes of a page-1 Middle segment: the record never reaches its Last.
	p0 := newTestPage()
	p0.segment(recover.SegmentFirst, bytes.Repeat([]byte("F"), recover.PageSize-recover.HeaderSize))
	p1 := newTestPage()
	p1.segment(recover.SegmentMiddle, bytes.Repeat([]byte("M"), recover.PageSize-recover.HeaderSize))
	full := concatPages(p0, p1)
	cut := full[:recover.PageSize+100] // 7 header bytes + 93 body bytes of the Middle

	out := runFeed(t, cut, 1)
	if len(out.records) != 0 {
		t.Fatalf("truncated record must not be emitted: %+v", out.records)
	}
	if len(out.damages) != 1 || out.damages[0].Kind != recover.DamageTruncated {
		t.Fatalf("want one truncated_record damage, got %+v", out.damages)
	}
	damage := out.damages[0]
	if damage.Start != 0 || damage.End != int64(len(cut)) {
		t.Fatalf("truncated range = [%d,%d), want [0,%d)", damage.Start, damage.End, len(cut))
	}
	assertEquivalentChunking(t, cut, out)

	// A stream ending inside the 7-byte header is reported as truncated header.
	partial := recover.AppendSegment(nil, recover.SegmentSingle, []byte("x"), recover.DefaultChecksumMask)[:3]
	headerOut := runFeed(t, partial, 1)
	if len(headerOut.damages) != 1 || headerOut.damages[0].Kind != recover.DamageTruncatedHeader {
		t.Fatalf("want truncated_header, got %+v", headerOut.damages)
	}
	if headerOut.damages[0].End != 3 {
		t.Fatalf("truncated header end = %d, want 3", headerOut.damages[0].End)
	}
}

// TestMixedFaultStreamByteVersus64K builds a 12-page stream combining a
// valid cross-page record, every fault class and valid recovery pages. It is
// the end-to-end proof of the chunk-independence guarantee.
func TestMixedFaultStreamByteVersus64K(t *testing.T) {
	mask := recover.DefaultChecksumMask

	// Pages 0-2: valid 70 KiB record spanning three pages.
	p0, p1, p2 := newTestPage(), newTestPage(), newTestPage()
	body := bytes.Repeat([]byte("Q"), 70_000)
	p0.segment(recover.SegmentFirst, body[:32761])
	p1.segment(recover.SegmentMiddle, body[32761:65522])
	p2.segment(recover.SegmentLast, body[65522:])

	// Page 3: orphan middle at the page start.
	p3 := newTestPage()
	orphanPayload := []byte("ORPHAN-MIDDLE")
	orphanLocal := p3.segment(recover.SegmentMiddle, orphanPayload)
	orphanAbsStart := int64(3*recover.PageSize + orphanLocal)
	orphanAbsEnd := orphanAbsStart + recover.HeaderSize + int64(len(orphanPayload))

	// Page 4: checksum-corrupt single at offset 0.
	p4 := newTestPage()
	corruptPayload := []byte("CORRUPT-CHECKSUM-RECORD")
	corruptLocal := p4.segment(recover.SegmentSingle, corruptPayload)
	p4.buf[corruptLocal+recover.HeaderSize+5] ^= 0xFF
	corruptAbsStart := int64(4*recover.PageSize + corruptLocal)
	corruptAbsEnd := corruptAbsStart + recover.HeaderSize + int64(len(corruptPayload))

	// Page 5: a valid First filler positions the bad header at offset 500;
	// the bad length is within the fragment cap but crosses the page end.
	p5 := newTestPage()
	p5.segment(recover.SegmentFirst, bytes.Repeat([]byte("F"), 493)) // 7+493 = 500
	var lengthHeader [recover.HeaderSize]byte
	binary.BigEndian.PutUint32(lengthHeader[0:4], mask)
	binary.BigEndian.PutUint16(lengthHeader[4:6], 32760)
	lengthHeader[6] = byte(recover.SegmentFirst)
	lengthOff := 500
	p5.rawHeader(lengthOff, lengthHeader)
	lengthAbsStart := int64(5*recover.PageSize + lengthOff)

	// Page 6: valid record after the length fault.
	p6 := newTestPage()
	good1 := []byte("GOOD1-AFTER-LENGTH")
	p6.segment(recover.SegmentSingle, good1)

	// Page 7: sequence break (First while a First record is open).
	p7 := newTestPage()
	seqFirstLocal := p7.segment(recover.SegmentFirst, []byte("OPEN-RECORD-DATA"))
	seqStrayLocal := p7.segment(recover.SegmentFirst, []byte("STRAY-FIRST"))
	seqRecStart := int64(7*recover.PageSize + seqFirstLocal)
	seqOffendingStart := int64(7*recover.PageSize + seqStrayLocal)

	// Page 8: valid record after the sequence break.
	p8 := newTestPage()
	good2 := []byte("GOOD2-AFTER-SEQUENCE")
	p8.segment(recover.SegmentSingle, good2)

	// Page 9: two packed single records.
	p9 := newTestPage()
	good3a := []byte("G3A")
	p9.segment(recover.SegmentSingle, good3a)
	good3b := bytes.Repeat([]byte("b"), 200)
	p9.segment(recover.SegmentSingle, good3b)

	// Page 10: record whose segment leaves a 3-byte zero tail.
	p10 := newTestPage()
	good4 := bytes.Repeat([]byte("P"), recover.PageSize-3-recover.HeaderSize)
	p10.segment(recover.SegmentSingle, good4)

	// Page 11: final valid record.
	p11 := newTestPage()
	good5 := []byte("FINAL-RECORD")
	p11.segment(recover.SegmentSingle, good5)

	stream := concatPages(p0, p1, p2, p3, p4, p5, p6, p7, p8, p9, p10, p11)
	if len(stream) != 12*recover.PageSize {
		t.Fatalf("stream length = %d", len(stream))
	}

	byteOut := runFeed(t, stream, 1)
	blockOut := runFeed(t, stream, 64<<10)
	assertSameOutput(t, byteOut, blockOut)
	assertEquivalentChunking(t, stream, byteOut)

	wantKinds := []recover.DamageKind{
		recover.DamageOrphanMiddle,
		recover.DamageChecksum,
		recover.DamageLengthOutOfPage,
		recover.DamageSequence,
	}
	if len(byteOut.damages) != len(wantKinds) {
		t.Fatalf("damage count = %d, want %d: %+v", len(byteOut.damages), len(wantKinds), byteOut.damages)
	}
	for i, want := range wantKinds {
		if byteOut.damages[i].Kind != want {
			t.Fatalf("damage[%d] = %s, want %s (all: %+v)", i, byteOut.damages[i].Kind, want, byteOut.damages)
		}
	}

	d0 := byteOut.damages[0]
	if d0.Start != orphanAbsStart || d0.End != orphanAbsEnd || d0.Page != 3 {
		t.Fatalf("orphan range wrong: %+v", d0)
	}
	d1 := byteOut.damages[1]
	if d1.Start != corruptAbsStart || d1.End != corruptAbsEnd || d1.Kind != recover.DamageChecksum {
		t.Fatalf("checksum range wrong: %+v", d1)
	}
	d2 := byteOut.damages[2]
	if d2.Start != lengthAbsStart || d2.End != int64(6*recover.PageSize) || d2.SkipEnd != int64(6*recover.PageSize) {
		t.Fatalf("length fault range wrong: %+v", d2)
	}
	d3 := byteOut.damages[3]
	if d3.Start != seqRecStart || d3.End != seqOffendingStart || d3.SkipEnd != int64(8*recover.PageSize) {
		t.Fatalf("sequence range wrong: %+v", d3)
	}

	wantPayloads := [][]byte{body, good1, good2, good3a, good3b, good4, good5}
	if len(byteOut.records) != len(wantPayloads) {
		t.Fatalf("recovered %d records, want %d: %+v", len(byteOut.records), len(wantPayloads), byteOut.records)
	}
	for i, want := range wantPayloads {
		if !bytes.Equal(byteOut.records[i].Data, want) {
			t.Fatalf("record %d payload mismatch (got %d bytes, want %d)", i, len(byteOut.records[i].Data), len(want))
		}
		assertRecordShape(t, byteOut.records[i])
	}
	if byteOut.stats.Records != int64(len(wantPayloads)) || byteOut.stats.Damages != 4 {
		t.Fatalf("stats = %+v", byteOut.stats)
	}
}

type oneByteReader struct {
	data []byte
	pos  int
}

func (r *oneByteReader) Read(p []byte) (int, error) {
	if r.pos >= len(r.data) {
		return 0, io.EOF
	}
	p[0] = r.data[r.pos]
	r.pos++
	return 1, nil
}

func TestDecodeAllReadersAndFinishedGuard(t *testing.T) {
	// Reuse the mixed stream construction through the public Decode helpers.
	stream := buildMixedFaultStream(t)

	byBytes, err := recover.DecodeBytes(stream)
	if err != nil {
		t.Fatalf("DecodeBytes: %v", err)
	}
	byteMachine := runFeed(t, stream, 1)
	if !reflect.DeepEqual(byBytes.Stats, byteMachine.stats) {
		t.Fatalf("DecodeBytes stats %+v != byte feed %+v", byBytes.Stats, byteMachine.stats)
	}
	if len(byBytes.Records) != len(byteMachine.records) || len(byBytes.Damages) != len(byteMachine.damages) {
		t.Fatalf("DecodeBytes counts records=%d damages=%d; want %d/%d",
			len(byBytes.Records), len(byBytes.Damages), len(byteMachine.records), len(byteMachine.damages))
	}
	for i := range byteMachine.damages {
		if !reflect.DeepEqual(byBytes.Damages[i], byteMachine.damages[i]) {
			t.Fatalf("damage %d mismatch via DecodeBytes", i)
		}
	}

	// A reader that returns one byte per Read is still equivalent.
	byReader, err := recover.DecodeAll(&oneByteReader{data: stream})
	if err != nil {
		t.Fatalf("DecodeAll one-byte reader: %v", err)
	}
	if !reflect.DeepEqual(byReader.Stats, byteMachine.stats) {
		t.Fatalf("one-byte reader stats %+v != %+v", byReader.Stats, byteMachine.stats)
	}

	// Writing after Finish is rejected with the exported sentinel.
	machine := recover.New()
	stats := machine.Finish()
	if stats.Records != 0 || stats.Damages != 0 {
		t.Fatalf("fresh machine stats = %+v", stats)
	}
	if _, err := machine.Write([]byte{0}); !errors.Is(err, recover.ErrFinished) {
		t.Fatalf("Write after Finish error = %v, want ErrFinished", err)
	}
	if err := machine.Close(); err != nil {
		t.Fatalf("Close: %v", err)
	}
}

func TestDecodeAllFromTempFile64KBlocks(t *testing.T) {
	stream := buildMixedFaultStream(t)
	path := t.TempDir() + "/stream.bin"
	if err := os.WriteFile(path, stream, 0o600); err != nil {
		t.Fatalf("write temp stream: %v", err)
	}
	file, err := os.Open(path)
	if err != nil {
		t.Fatalf("open temp stream: %v", err)
	}
	defer file.Close()

	result, err := recover.DecodeAll(file) // internal reader buffer is 64 KiB
	if err != nil {
		t.Fatalf("DecodeAll file: %v", err)
	}
	byteOut := runFeed(t, stream, 1)
	if !reflect.DeepEqual(result.Stats, byteOut.stats) {
		t.Fatalf("file 64K stats %+v != byte stats %+v", result.Stats, byteOut.stats)
	}
	if len(result.Records) != len(byteOut.records) || len(result.Damages) != len(byteOut.damages) {
		t.Fatalf("file counts records=%d damages=%d; byte records=%d damages=%d",
			len(result.Records), len(result.Damages), len(byteOut.records), len(byteOut.damages))
	}
	for i := range byteOut.damages {
		if !reflect.DeepEqual(result.Damages[i], byteOut.damages[i]) {
			t.Fatalf("file damage[%d] mismatch", i)
		}
	}
	for i, want := range byteOut.records {
		if !bytes.Equal(result.Records[i].Data, want.Data) {
			t.Fatalf("file record[%d] payload mismatch", i)
		}
	}
}

// buildMixedFaultStream duplicates the layout of TestMixedFaultStreamByteVersus64K
// so the Decode helper test stays independent.
func buildMixedFaultStream(t *testing.T) []byte {
	t.Helper()
	p0, p1, p2 := newTestPage(), newTestPage(), newTestPage()
	body := bytes.Repeat([]byte("Q"), 70_000)
	p0.segment(recover.SegmentFirst, body[:32761])
	p1.segment(recover.SegmentMiddle, body[32761:65522])
	p2.segment(recover.SegmentLast, body[65522:])

	p3 := newTestPage()
	p3.segment(recover.SegmentMiddle, []byte("ORPHAN-MIDDLE"))

	p4 := newTestPage()
	corruptLocal := p4.segment(recover.SegmentSingle, []byte("CORRUPT-CHECKSUM-RECORD"))
	p4.buf[corruptLocal+recover.HeaderSize+5] ^= 0xFF

	p5 := newTestPage()
	p5.segment(recover.SegmentFirst, bytes.Repeat([]byte("F"), 493))
	var lengthHeader [recover.HeaderSize]byte
	binary.BigEndian.PutUint32(lengthHeader[0:4], recover.DefaultChecksumMask)
	binary.BigEndian.PutUint16(lengthHeader[4:6], 32760)
	lengthHeader[6] = byte(recover.SegmentFirst)
	p5.rawHeader(500, lengthHeader)

	p6 := newTestPage()
	p6.segment(recover.SegmentSingle, []byte("GOOD1-AFTER-LENGTH"))

	p7 := newTestPage()
	p7.segment(recover.SegmentFirst, []byte("OPEN-RECORD-DATA"))
	p7.segment(recover.SegmentFirst, []byte("STRAY-FIRST"))

	p8 := newTestPage()
	p8.segment(recover.SegmentSingle, []byte("GOOD2-AFTER-SEQUENCE"))

	p9 := newTestPage()
	p9.segment(recover.SegmentSingle, []byte("G3A"))
	p9.segment(recover.SegmentSingle, bytes.Repeat([]byte("b"), 200))

	p10 := newTestPage()
	p10.segment(recover.SegmentSingle, bytes.Repeat([]byte("P"), recover.PageSize-3-recover.HeaderSize))

	p11 := newTestPage()
	p11.segment(recover.SegmentSingle, []byte("FINAL-RECORD"))

	return concatPages(p0, p1, p2, p3, p4, p5, p6, p7, p8, p9, p10, p11)
}

// TestRandomizedChunkAndMutationEquivalence generates random valid streams,
// mutates copies at random offsets and proves that byte-wise feeding and
// random fixed-block feeding always converge to identical records and damage
// events, while the machine never panics on arbitrary bytes.
func TestRandomizedChunkAndMutationEquivalence(t *testing.T) {
	rng := rand.New(rand.NewSource(20261209))

	for iteration := 0; iteration < 24; iteration++ {
		var buffer bytes.Buffer
		writer := recover.NewStreamWriter(&buffer)
		recordCount := 1 + rng.Intn(24)
		expected := make([][]byte, recordCount)
		for i := 0; i < recordCount; i++ {
			size := rng.Intn(90_000)
			record := make([]byte, size)
			for j := range record {
				record[j] = byte(rng.Intn(256))
			}
			expected[i] = record
			if err := writer.WriteRecord(record); err != nil {
				t.Fatalf("iteration %d: WriteRecord: %v", iteration, err)
			}
		}
		if err := writer.Close(); err != nil {
			t.Fatalf("iteration %d: Close: %v", iteration, err)
		}
		clean := buffer.Bytes()

		cleanByte := runFeed(t, clean, 1)
		if cleanByte.stats.Damages != 0 {
			t.Fatalf("iteration %d: random clean stream has damages: %+v", iteration, cleanByte.damages)
		}
		if len(cleanByte.records) != recordCount {
			t.Fatalf("iteration %d: recovered %d records, want %d", iteration, len(cleanByte.records), recordCount)
		}
		for i, want := range expected {
			if !bytes.Equal(cleanByte.records[i].Data, want) {
				t.Fatalf("iteration %d record %d mismatch", iteration, i)
			}
		}

		chunk := 1 + rng.Intn(5000)
		cleanChunk := runFeed(t, clean, chunk)
		assertSameOutput(t, cleanByte, cleanChunk)

		// Mutate the stream in place with a seeded number of byte flips.
		mutated := append([]byte(nil), clean...)
		mutations := rng.Intn(40)
		for m := 0; m < mutations; m++ {
			offset := rng.Intn(len(mutated))
			mutated[offset] ^= byte(1 + rng.Intn(255))
		}

		mutByte := runFeed(t, mutated, 1)
		for _, candidateChunk := range []int{1, 3, 7, chunk, 64 << 10} {
			mutChunk := runFeed(t, mutated, candidateChunk)
			assertSameOutput(t, mutByte, mutChunk)
		}
	}
}
