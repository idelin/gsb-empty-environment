package zipstream_test

import (
	"bytes"
	"errors"
	"fmt"
	"hash/crc32"
	"testing"

	"formal.local/w11-3a34e05762/zipstream"
)

func u32ptr(v uint32) *uint32 { return &v }

func mustParseOK(t *testing.T, data []byte, plan chunkPlan, opts ...zipstream.Option) []zipstream.Record {
	t.Helper()
	c, err := parseBytes(t, data, plan, opts...)
	if err != nil {
		t.Fatalf("unexpected parse error under %s: %v", plan.name, err)
	}
	return c.Records()
}

func requireStreamError(t *testing.T, err error, wantKind error, wantOffset int64) *zipstream.Error {
	t.Helper()
	if err == nil {
		t.Fatalf("expected error wrapping %v, got nil", wantKind)
	}
	pe, ok := zipstream.AsError(err)
	if !ok {
		t.Fatalf("expected *zipstream.Error, got %T: %v", err, err)
	}
	if !errors.Is(err, wantKind) {
		t.Fatalf("error %v does not wrap %v", err, wantKind)
	}
	if wantOffset >= 0 && pe.Offset != wantOffset {
		t.Fatalf("offset = %d, want %d (error: %v)", pe.Offset, wantOffset, err)
	}
	return pe
}

// TestHandcraftedDescriptorAndZip64Matrix covers every wire variant from the
// task spec: Store/Deflate, signed 16-byte and unsigned 12-byte descriptors,
// absent descriptors, ZIP64 0x0001 extra with 64-bit lengths and mixed
// unknown/timestamp extra fields, under split patterns.
func TestHandcraftedDescriptorAndZip64Matrix(t *testing.T) {
	contentStore := []byte("stored-known-front-content-0123456789")
	contentDeflate := repeatBytes("deflate-known-front-", 80)
	contentRand := randomBytes(300, 3)
	mixedExtra := append(extTimeExtraField(), unknownExtraField(0x9999, []byte("abc"))...)

	params := []entryParams{
		{name: "s-signed.txt", method: 0, content: contentStore, frontCorrect: true, desc: descSigned16},
		{name: "s-unsigned.txt", method: 0, content: contentStore, frontCorrect: true, desc: descUnsigned12},
		{name: "d-signed.txt", method: 8, content: contentDeflate, frontCorrect: true, desc: descSigned16},
		{name: "d-unsigned.txt", method: 8, content: contentDeflate, frontCorrect: true, desc: descUnsigned12},
		{name: "z64-store.bin", method: 0, content: contentRand, zip64: true, frontCorrect: true, desc: descSigned16, extra: extTimeExtraField()},
		{name: "z64-deflate.bin", method: 8, content: contentDeflate, zip64: true, frontCorrect: true, desc: descUnsigned12, extra: mixedExtra},
		{name: "no-desc-store.txt", method: 0, content: contentStore, flags: 0x0000, frontCorrect: true, desc: descAbsent},
		{name: "no-desc-deflate.txt", method: 8, content: contentDeflate, flags: 0x0000, frontCorrect: true, desc: descAbsent},
	}
	layouts := make([]entryLayout, 0, len(params))
	want := make([]refEntry, 0, len(params))
	for _, p := range params {
		layouts = append(layouts, buildEntry(t, p))
		want = append(want, refEntry{Name: p.name, Method: p.method, Content: p.content})
	}
	data, _ := concatEntries(layouts...)

	plans := []chunkPlan{fixedPlan(1), fixedPlan(2), fixedPlan(5), randomPlan(5, 17), fixedPlan(4096)}
	for _, plan := range plans {
		t.Run(plan.name, func(t *testing.T) {
			records := mustParseOK(t, data, plan)
			if len(records) != len(want) {
				t.Fatalf("got %d records want %d", len(records), len(want))
			}
			for i, w := range want {
				e := records[i].Entry
				if e.Name != w.Name || e.Method != w.Method || !bytes.Equal(records[i].Payload, w.Content) {
					t.Errorf("[%d] sequence mismatch: name=%q method=%d payload=%d want %q/%d/%d",
						i, e.Name, e.Method, len(records[i].Payload), w.Name, w.Method, len(w.Content))
				}
				if e.CRC32 != crcChecksum(w.Content) || e.UncompressedSize != int64(len(w.Content)) {
					t.Errorf("[%d] verified metadata wrong: crc=%08x usize=%d", i, e.CRC32, e.UncompressedSize)
				}
				switch params[i].desc {
				case descAbsent:
					if e.DataDescriptor || e.DescriptorSigned {
						t.Errorf("[%d] expected no descriptor, got %+v", i, e)
					}
				case descSigned16:
					if !e.DataDescriptor || !e.DescriptorSigned {
						t.Errorf("[%d] expected signed descriptor, got %+v", i, e)
					}
				case descUnsigned12:
					if !e.DataDescriptor || e.DescriptorSigned {
						t.Errorf("[%d] expected unsigned descriptor, got %+v", i, e)
					}
				}
				if params[i].zip64 && !e.Zip64 {
					t.Errorf("[%d] expected ZIP64 flag", i)
				}
			}
		})
	}
}

func crcChecksum(b []byte) uint32 { return crc32.ChecksumIEEE(b) }

// TestNoDescriptorDeflateFollowedByEntry exercises pump over-read pushback
// when a descriptor-less deflate entry is immediately followed by another
// local header inside the same fed window.
func TestNoDescriptorDeflateFollowedByEntry(t *testing.T) {
	dContent := repeatBytes("descriptor-less-deflate-", 60)
	sContent := []byte("following-stored-entry")
	first := buildEntry(t, entryParams{name: "noddesc-d.txt", method: 8, content: dContent, flags: 0x0000, frontCorrect: true, desc: descAbsent})
	second := buildEntry(t, entryParams{name: "next/s.txt", method: 0, content: sContent, frontCorrect: true, desc: descSigned16})
	data, _ := concatEntries(first, second)
	for _, plan := range []chunkPlan{fixedPlan(1), fixedPlan(3), fixedPlan(4096), randomPlan(9, 33)} {
		t.Run(plan.name, func(t *testing.T) {
			records := mustParseOK(t, data, plan)
			if len(records) != 2 {
				t.Fatalf("got %d records", len(records))
			}
			if records[0].Entry.Name != "noddesc-d.txt" || !bytes.Equal(records[0].Payload, dContent) {
				t.Fatalf("first entry mismatch: %q %d bytes", records[0].Entry.Name, len(records[0].Payload))
			}
			if records[1].Entry.Name != "next/s.txt" || !bytes.Equal(records[1].Payload, sContent) {
				t.Fatalf("second entry mismatch: %q %d bytes", records[1].Entry.Name, len(records[1].Payload))
			}
		})
	}
}

// TestPathTraversalInterception verifies precise offsets for forged nested
// traversal names and absolute/Windows/UNC forms.
func TestPathTraversalInterception(t *testing.T) {
	cases := []struct {
		name     string
		compOff  int
		wantKind error
	}{
		{name: "../evil", compOff: 0},
		{name: "../../etc/passwd", compOff: 0},
		{name: "dir/../../evil", compOff: 4},
		{name: "a/b/../../../x", compOff: 4},
		{name: "deep/nested/../../../../tmp/x", compOff: len("deep/nested/")},
		{name: `..\..\windows\system32\x`, compOff: 0},
		{name: `sub\..\evil`, compOff: 4},
		{name: "/etc/passwd", compOff: 0},
		{name: `C:\Windows\System32\config`, compOff: 0},
		{name: "//server/share/secret", compOff: 0},
		{name: "ok/../../forged", compOff: 3},
		{name: "..", compOff: 0},
		{name: "a/..", compOff: 2},
	}
	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			layout := buildEntry(t, entryParams{
				name: tc.name, method: 0, content: []byte("x"), frontCorrect: true, desc: descSigned16,
			})
			wantOffset := layout.nameOff + int64(tc.compOff)
			for _, plan := range []chunkPlan{fixedPlan(1), randomPlan(17, 5)} {
				c := zipstream.NewCollector()
				p := zipstream.NewParser(c)
				if err := feedChunks(p, layout.bytes, plan); err != nil {
					requireStreamError(t, err, zipstream.ErrUnsafePath, wantOffset)
					return
				}
				err := p.Finish()
				requireStreamError(t, err, zipstream.ErrUnsafePath, wantOffset)
			}
		})
	}
}

func TestPathPolicyOptions(t *testing.T) {
	layout := buildEntry(t, entryParams{
		name: "../allowed-when-strict-off.txt", method: 0, content: []byte("data"),
		frontCorrect: true, desc: descSigned16,
	})
	records := mustParseOK(t, layout.bytes, fixedPlan(1), zipstream.WithStrictPaths(false))
	if len(records) != 1 || records[0].Entry.Name != "../allowed-when-strict-off.txt" {
		t.Fatalf("strict-disabled parse failed: %+v", records)
	}

	customErr := errors.New("custom name policy rejection")
	p := zipstream.NewParser(zipstream.NopHandler{}, zipstream.WithNameValidator(func(name string) error {
		if name == "bad-custom.txt" {
			return customErr
		}
		return nil
	}))
	l2 := buildEntry(t, entryParams{name: "bad-custom.txt", method: 0, content: []byte("x"), frontCorrect: true})
	if err := p.Feed(l2.bytes); err != customErr {
		t.Fatalf("custom validator error = %v, want %v", err, customErr)
	}
}

// TestChecksumAndLengthViolations mutates one field at a time and checks the
// exact annotated offset and category.
func TestChecksumAndLengthViolations(t *testing.T) {
	content := []byte("violation-check-content-bytes-1234567890")

	t.Run("descriptor crc mutation", func(t *testing.T) {
		l := buildEntry(t, entryParams{name: "crc.bin", method: 0, content: content, frontCorrect: true, desc: descSigned16})
		data := append([]byte(nil), l.bytes...)
		data[l.descCRCOff] ^= 0xFF
		_, err := parseBytes(t, data, fixedPlan(1))
		requireStreamError(t, err, zipstream.ErrChecksum, l.descCRCOff)
	})

	t.Run("payload byte mutation", func(t *testing.T) {
		l := buildEntry(t, entryParams{name: "payload.bin", method: 0, content: content, frontCorrect: true, desc: descUnsigned12})
		data := append([]byte(nil), l.bytes...)
		data[l.payloadOff+1] ^= 0x01
		_, err := parseBytes(t, data, fixedPlan(3))
		requireStreamError(t, err, zipstream.ErrChecksum, l.descCRCOff)
	})

	t.Run("descriptor compressed size mutation", func(t *testing.T) {
		l := buildEntry(t, entryParams{name: "csize.bin", method: 0, content: content, frontCorrect: true, desc: descSigned16})
		data := append([]byte(nil), l.bytes...)
		data[l.descCOff] += 1
		_, err := parseBytes(t, data, fixedPlan(1))
		requireStreamError(t, err, zipstream.ErrLengthMismatch, l.descCOff)
	})

	t.Run("descriptor uncompressed size mutation", func(t *testing.T) {
		l := buildEntry(t, entryParams{name: "usize.bin", method: 0, content: content, frontCorrect: true, desc: descSigned16})
		data := append([]byte(nil), l.bytes...)
		data[l.descUOff] ^= 0x80
		_, err := parseBytes(t, data, randomPlan(3, 9))
		requireStreamError(t, err, zipstream.ErrLengthMismatch, l.descUOff)
	})

	t.Run("front crc mismatch", func(t *testing.T) {
		l := buildEntry(t, entryParams{
			name: "front-crc.bin", method: 0, content: content,
			frontCRC: u32ptr(0xDEADBEEF), desc: descSigned16,
		})
		_, err := parseBytes(t, l.bytes, fixedPlan(1))
		requireStreamError(t, err, zipstream.ErrChecksum, l.frontCRCOff)
	})

	t.Run("front uncompressed size mismatch", func(t *testing.T) {
		l := buildEntry(t, entryParams{
			name: "front-u.bin", method: 0, content: content,
			frontCorrect: true, frontU32: u32ptr(uint32(len(content) + 7)), desc: descSigned16,
		})
		_, err := parseBytes(t, l.bytes, fixedPlan(1))
		requireStreamError(t, err, zipstream.ErrLengthMismatch, l.frontUOff)
	})

	t.Run("front compressed size shift misaligns descriptor", func(t *testing.T) {
		l := buildEntry(t, entryParams{
			name: "front-c.bin", method: 0, content: content,
			frontCorrect: true, frontC32: u32ptr(uint32(len(content) + 1)), desc: descSigned16,
		})
		// The parser consumes one descriptor signature byte as payload and
		// then parses an unsigned descriptor one byte late; the CRC field is
		// reported at the shifted descriptor start.
		_, err := parseBytes(t, l.bytes, fixedPlan(1))
		requireStreamError(t, err, zipstream.ErrChecksum, l.descOff+1)
	})

	t.Run("corrupt deflate payload is intercepted", func(t *testing.T) {
		l := buildEntry(t, entryParams{
			name: "bad-deflate.bin", method: 8, content: repeatBytes("deflate-corrupt-check-", 40),
			frontCorrect: true, desc: descSigned16,
		})
		data := append([]byte(nil), l.bytes...)
		data[l.payloadOff+2] ^= 0xFF
		for _, plan := range []chunkPlan{fixedPlan(1), fixedPlan(8), randomPlan(5, 31)} {
			_, err := parseBytes(t, data, plan)
			if err == nil {
				t.Fatalf("%s: expected corruption error", plan.name)
			}
			pe, ok := zipstream.AsError(err)
			if !ok {
				t.Fatalf("%s: non-Error failure %T: %v", plan.name, err, err)
			}
			if !errors.Is(err, zipstream.ErrDeflate) && !errors.Is(err, zipstream.ErrChecksum) {
				t.Fatalf("%s: unexpected category: %v", plan.name, err)
			}
			if pe.Offset < l.payloadOff || pe.Offset > l.descOff+int64(l.descLen) {
				t.Fatalf("%s: offset %d outside entry [%d,%d]", plan.name, pe.Offset, l.payloadOff, l.descOff+int64(l.descLen))
			}
		}
	})
}

// TestTruncationEveryPrefix feeds every prefix of a complete multi-entry
// stream one byte at a time and checks that non-boundary prefixes report
// ErrTruncated exactly at the prefix length, while true boundaries succeed.
func TestTruncationEveryPrefix(t *testing.T) {
	e1 := buildEntry(t, entryParams{name: "one.txt", method: 0, content: []byte("alpha-alpha-alpha"), frontCorrect: true, desc: descSigned16})
	e2 := buildEntry(t, entryParams{name: "two.txt", method: 8, content: repeatBytes("beta-", 50), frontCorrect: true, desc: descUnsigned12})
	e3 := buildEntry(t, entryParams{name: "three.txt", method: 0, content: []byte("gamma-gamma"), frontCorrect: true, desc: descSigned16, extra: extTimeExtraField()})
	data, layouts := concatEntries(e1, e2, e3)

	boundaries := map[int64]bool{0: true}
	var completeAt []int
	for i, l := range layouts {
		end := l.descOff + int64(l.descLen)
		boundaries[end] = true
		completeAt = append(completeAt, i+1)
	}
	boundaries[int64(len(data))] = true

	for cut := 0; cut <= len(data); cut++ {
		prefix := data[:cut]
		c := zipstream.NewCollector()
		p := zipstream.NewParser(c)
		if err := feedChunks(p, prefix, fixedPlan(1)); err != nil {
			if boundaries[int64(cut)] {
				t.Fatalf("cut=%d is a boundary but Feed errored: %v", cut, err)
			}
			requireStreamError(t, err, zipstream.ErrTruncated, int64(cut))
			continue
		}
		err := p.Finish()
		if boundaries[int64(cut)] {
			if err != nil {
				t.Fatalf("boundary cut=%d: Finish error: %v", cut, err)
			}
			wantRecords := 0
			for _, end := range []int{
				int(layouts[0].descOff + int64(layouts[0].descLen)),
				int(layouts[1].descOff + int64(layouts[1].descLen)),
				int(layouts[2].descOff + int64(layouts[2].descLen)),
			} {
				if cut >= end {
					wantRecords++
				}
			}
			if got := len(c.Records()); got != wantRecords {
				t.Fatalf("cut=%d: got %d records, want %d", cut, got, wantRecords)
			}
			continue
		}
		requireStreamError(t, err, zipstream.ErrTruncated, int64(cut))
	}
}

// TestResetReuse verifies Reset clears sticky error state and buffers and the
// same Parser can process independent streams.
func TestResetReuse(t *testing.T) {
	collector := zipstream.NewCollector()
	p := zipstream.NewParser(collector)

	a := buildEntry(t, entryParams{name: "a.txt", method: 0, content: []byte("stream-A"), frontCorrect: true})
	if err := feedChunks(p, a.bytes, fixedPlan(1)); err != nil {
		t.Fatal(err)
	}
	if err := p.Finish(); err != nil {
		t.Fatal(err)
	}
	if len(collector.Records()) != 1 || collector.Records()[0].Entry.Name != "a.txt" {
		t.Fatalf("stream A records: %+v", collector.Records())
	}

	p.Reset()
	collector.Reset()
	b := buildEntry(t, entryParams{name: "b.txt", method: 8, content: repeatBytes("stream-B-", 30), frontCorrect: true, desc: descUnsigned12})
	if err := feedChunks(p, b.bytes, randomPlan(5, 13)); err != nil {
		t.Fatal(err)
	}
	if err := p.Finish(); err != nil {
		t.Fatal(err)
	}
	recs := collector.Records()
	if len(recs) != 1 || recs[0].Entry.Name != "b.txt" || !bytes.Equal(recs[0].Payload, repeatBytes("stream-B-", 30)) {
		t.Fatalf("stream B records: %+v", recs)
	}

	// Sticky failure then Reset recovery.
	bad := append([]byte(nil), a.bytes...)
	bad[a.descCRCOff] ^= 0xFF
	if err := p.Feed(bad); err == nil {
		t.Fatal("expected corrupted stream to fail")
	}
	if err := p.Feed(a.bytes); err == nil {
		t.Fatal("sticky parser should reject Feed after error")
	}
	p.Reset()
	collector.Reset()
	if err := feedChunks(p, a.bytes, fixedPlan(1)); err != nil {
		t.Fatalf("after reset feed: %v", err)
	}
	if err := p.Finish(); err != nil {
		t.Fatalf("after reset finish: %v", err)
	}
	if len(collector.Records()) != 1 {
		t.Fatalf("after reset records = %d", len(collector.Records()))
	}
}

// TestRandomChunkStress runs a larger mixed stream through many seeded
// random split profiles and compares against the builder intent.
func TestRandomChunkStress(t *testing.T) {
	if testing.Short() {
		t.Skip("skipping stress in -short mode")
	}
	params := []entryParams{
		{name: "stress/store-64k.bin", method: 0, content: randomBytes(64<<10, 101), frontCorrect: true, desc: descSigned16, extra: extTimeExtraField()},
		{name: "stress/deflate-256k.txt", method: 8, content: repeatBytes("stress-pattern-0123456789-", 12000), frontCorrect: true, desc: descUnsigned12},
		{name: "stress/z64-mixed.bin", method: 0, content: randomBytes(16<<10, 202), zip64: true, frontCorrect: true, desc: descSigned16, extra: unknownExtraField(0xCAFE, []byte("tail-extra"))},
		{name: "stress/empty.txt", method: 8, content: nil, frontCorrect: true, desc: descSigned16},
	}
	layouts := make([]entryLayout, 0, len(params))
	for _, p := range params {
		layouts = append(layouts, buildEntry(t, p))
	}
	data, _ := concatEntries(layouts...)

	plans := []chunkPlan{
		randomPlan(1001, 1),
		randomPlan(1002, 3),
		randomPlan(1003, 16),
		randomPlan(1004, 128),
		randomPlan(1005, 4096),
		fixedPlan(1),
	}
	for _, plan := range plans {
		t.Run(fmt.Sprintf("plan-%s", plan.name), func(t *testing.T) {
			records := mustParseOK(t, data, plan)
			if len(records) != len(params) {
				t.Fatalf("records=%d want=%d", len(records), len(params))
			}
			for i, p := range params {
				if records[i].Entry.Name != p.name || !bytes.Equal(records[i].Payload, p.content) {
					t.Fatalf("entry %d (%s) mismatch: payload %d vs %d", i, p.name, len(records[i].Payload), len(p.content))
				}
			}
		})
	}
}

// TestHeaderLevelViolations checks precise offsets for bad signatures,
// encryption flag, unsupported methods and broken ZIP64 extras.
func TestHeaderLevelViolations(t *testing.T) {
	t.Run("bad signature at offset zero", func(t *testing.T) {
		p := zipstream.NewParser(zipstream.NopHandler{})
		err := p.Feed(append([]byte("PK\x00\x00"), make([]byte, 40)...))
		requireStreamError(t, err, zipstream.ErrBadSignature, 0)
	})

	t.Run("encrypted flag", func(t *testing.T) {
		l := buildEntry(t, entryParams{name: "enc.bin", method: 0, content: []byte("x"), flags: 0x0001, frontCorrect: true})
		_, err := parseBytes(t, l.bytes, fixedPlan(1))
		requireStreamError(t, err, zipstream.ErrEncrypted, 6)
	})

	t.Run("unsupported method", func(t *testing.T) {
		l := buildEntry(t, entryParams{name: "m.bin", method: 99, content: []byte("x"), frontCorrect: true})
		_, err := parseBytes(t, l.bytes, fixedPlan(1))
		requireStreamError(t, err, zipstream.ErrUnsupportedMethod, 8)
	})

	t.Run("zip64 marker without extra", func(t *testing.T) {
		l := buildEntry(t, entryParams{
			name: "z64missing.bin", method: 0, content: []byte("x"),
			frontC32: u32ptr(0xFFFFFFFF), frontU32: u32ptr(0xFFFFFFFF), desc: descSigned16,
		})
		_, err := parseBytes(t, l.bytes, fixedPlan(1))
		requireStreamError(t, err, zipstream.ErrBadExtra, l.extraOff)
	})

	t.Run("truncated extra field header", func(t *testing.T) {
		l := buildEntry(t, entryParams{
			name: "extra.bin", method: 0, content: []byte("x"), frontCorrect: true,
			extra: []byte{0x01, 0x00}, // only a tag, no length
		})
		_, err := parseBytes(t, l.bytes, fixedPlan(1))
		requireStreamError(t, err, zipstream.ErrBadExtra, l.extraOff)
	})
}
