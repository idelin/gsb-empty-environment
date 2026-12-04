package avrosec

import (
	"bytes"
	"compress/zlib"
	"errors"
	"fmt"
	"math"
	"strings"
	"testing"
)

// ---------------------------------------------------------------------------
// Minimal independent OCF/Avro binary wire builders for test fixtures.
// ---------------------------------------------------------------------------

func appendUvarint(buf []byte, u uint64) []byte {
	for u >= 0x80 {
		buf = append(buf, byte(u)|0x80)
		u >>= 7
	}
	return append(buf, byte(u))
}

func appendLong(buf []byte, v int64) []byte {
	return appendUvarint(buf, zigzagEncode(v))
}

func appendString(buf []byte, s string) []byte {
	buf = appendLong(buf, int64(len(s)))
	return append(buf, s...)
}

func appendBytesValue(buf []byte, b []byte) []byte {
	buf = appendLong(buf, int64(len(b)))
	return append(buf, b...)
}

func testSync(seed byte) []byte {
	s := make([]byte, SyncSize)
	for i := range s {
		s[i] = seed + byte(i*13)
	}
	return s
}

type metaKV struct {
	key   string
	value []byte
}

func buildHeaderCustom(sync []byte, kvs ...metaKV) []byte {
	var h []byte
	h = append(h, MagicPrefix...)
	h = appendLong(h, int64(len(kvs)))
	for _, kv := range kvs {
		h = appendString(h, kv.key)
		h = appendBytesValue(h, kv.value)
	}
	h = appendLong(h, 0) // end metadata map
	h = append(h, sync...)
	return h
}

func buildHeader(schema, codec string, sync []byte) []byte {
	kvs := []metaKV{{key: "avro.schema", value: []byte(schema)}}
	if codec != "" {
		kvs = append(kvs, metaKV{key: "avro.codec", value: []byte(codec)})
	}
	return buildHeaderCustom(sync, kvs...)
}

func buildBlock(count int64, body, sync []byte) []byte {
	b := appendLong(nil, count)
	b = appendLong(b, int64(len(body)))
	b = append(b, body...)
	b = append(b, sync...)
	return b
}

func buildContainer(schema, codec string, sync []byte, blocks ...[]byte) []byte {
	data := buildHeader(schema, codec, sync)
	for _, blk := range blocks {
		data = append(data, blk...)
	}
	return data
}

// ---------------------------------------------------------------------------
// Schemas and record encodings for the "normal" fixture.
// ---------------------------------------------------------------------------

const normalSchema = `{
  "type": "record",
  "name": "Event",
  "namespace": "example",
  "fields": [
    {"name": "id", "type": "long"},
    {"name": "name", "type": "string"},
    {"name": "tags", "type": {"type": "array", "items": "string"}},
    {"name": "attrs", "type": {"type": "map", "values": "int"}},
    {"name": "active", "type": "boolean"},
    {"name": "blob", "type": "bytes"}
  ]
}`

const stringRecordSchema = `{"type":"record","name":"S","fields":[{"name":"s","type":"string"}]}`

func encodeEventAlice() []byte {
	var b []byte
	b = appendLong(b, 42) // id
	b = appendString(b, "alice")
	// tags: array<string> ["x","y"]
	b = appendLong(b, 2) // array block count
	b = appendString(b, "x")
	b = appendString(b, "y")
	b = appendLong(b, 0) // array terminator
	// attrs: map<string,int> {"n": 7}
	b = appendLong(b, 1) // map block count
	b = appendString(b, "n")
	b = appendLong(b, 7)
	b = appendLong(b, 0) // map terminator
	b = append(b, 0x01)  // active = true
	b = appendBytesValue(b, []byte{0xde, 0xad, 0xbe, 0xef})
	return b
}

func encodeEventBob() []byte {
	var b []byte
	b = appendLong(b, -1) // id (negative long is legal payload)
	b = appendString(b, "bob")
	b = appendLong(b, 0)         // empty tags array
	b = appendLong(b, 0)         // empty attrs map
	b = append(b, 0x00)          // active = false
	b = appendBytesValue(b, nil) // empty bytes
	return b
}

// ---------------------------------------------------------------------------
// Assertion helpers.
// ---------------------------------------------------------------------------

func findCode(rep *Report, code Code) *Finding {
	for i := range rep.Findings {
		if rep.Findings[i].Code == code {
			return &rep.Findings[i]
		}
	}
	return nil
}

func requireCode(t *testing.T, rep *Report, code Code) *Finding {
	t.Helper()
	f := findCode(rep, code)
	if f == nil {
		codes := make([]Code, 0, len(rep.Findings))
		for _, x := range rep.Findings {
			codes = append(codes, x.Code)
		}
		t.Fatalf("expected finding %s, got %d findings: %v", code, len(rep.Findings), codes)
	}
	return f
}

func requireOK(t *testing.T, rep *Report) {
	t.Helper()
	if !rep.OK() {
		t.Fatalf("expected valid report, got blocking findings:\n%v", rep.Err())
	}
}

// ---------------------------------------------------------------------------
// Varint / ZigZag unit tests.
// ---------------------------------------------------------------------------

func TestReadUvarintBoundsAndOverflow(t *testing.T) {
	cases := []struct {
		name string
		in   []byte
		want uint64
		n    int
		err  error
	}{
		{"zero", []byte{0x00}, 0, 1, nil},
		{"one", []byte{0x01}, 1, 1, nil},
		{"max single byte", []byte{0x7f}, 127, 1, nil},
		{"two bytes", []byte{0x80, 0x01}, 128, 2, nil},
		{"uint64 max", []byte{0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x01}, math.MaxUint64, 10, nil},
		{"tenth byte overflow bits", []byte{0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x02}, 0, 10, ErrVarintOverflow},
		{"eleven bytes", bytes.Repeat([]byte{0xff}, 11), 0, 10, ErrVarintTooLong},
		{"truncated continuation", []byte{0x80}, 0, 1, ErrVarintTruncated},
	}
	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			got, n, err := readUvarint(tc.in)
			if !errors.Is(err, tc.err) {
				t.Fatalf("err = %v, want %v", err, tc.err)
			}
			if tc.err == nil && (got != tc.want || n != tc.n) {
				t.Fatalf("readUvarint = (%d,%d), want (%d,%d)", got, n, tc.want, tc.n)
			}
		})
	}

	for _, v := range []int64{0, 1, -1, 2, -2, 42, -42, math.MaxInt64, math.MinInt64} {
		if got := zigzagDecode(zigzagEncode(v)); got != v {
			t.Fatalf("zigzag round trip failed for %d: encoded=%d decoded=%d", v, zigzagEncode(v), got)
		}
	}
}

// ---------------------------------------------------------------------------
// Normal containers.
// ---------------------------------------------------------------------------

func TestScanNormalContainerTwoBlocks(t *testing.T) {
	sync := testSync(0x20)
	data := buildHeader(normalSchema, CodecNull, sync)
	data = append(data, buildBlock(1, encodeEventAlice(), sync)...)
	data = append(data, buildBlock(1, encodeEventBob(), sync)...)

	rep := Scan(data)
	requireOK(t, rep)
	if len(rep.Findings) != 0 {
		t.Fatalf("expected zero findings, got %v", rep.Findings)
	}
	if !rep.MagicOK || rep.Codec != CodecNull {
		t.Fatalf("unexpected header state: magic=%v codec=%q", rep.MagicOK, rep.Codec)
	}
	if !bytes.Equal(rep.SyncMarker, sync) {
		t.Fatal("header sync marker not preserved")
	}
	if len(rep.Blocks) != 2 {
		t.Fatalf("expected 2 blocks, got %d", len(rep.Blocks))
	}
	for i, blk := range rep.Blocks {
		if !blk.SyncOK {
			t.Errorf("block %d sync marker mismatch", i)
		}
		if !blk.BodyInspected || blk.RecordsSampled != 1 {
			t.Errorf("block %d not fully inspected: %+v", i, blk)
		}
	}
	if err := Validate(data); err != nil {
		t.Fatalf("Validate rejected normal container: %v", err)
	}
}

func TestScanCodecOmittedDefaultsToNull(t *testing.T) {
	sync := testSync(0x40)
	data := buildHeader(normalSchema, "", sync) // no avro.codec entry
	data = append(data, buildBlock(1, encodeEventBob(), sync)...)

	rep := Scan(data)
	requireOK(t, rep)
	if rep.Codec != CodecNull {
		t.Fatalf("omitted codec should default to null, got %q", rep.Codec)
	}
}

func TestScanNormalDeflateBlock(t *testing.T) {
	sync := testSync(0x30)
	var compressed bytes.Buffer
	writer := zlib.NewWriter(&compressed)
	if _, err := writer.Write(encodeEventAlice()); err != nil {
		t.Fatal(err)
	}
	if err := writer.Close(); err != nil {
		t.Fatal(err)
	}

	data := buildContainer(normalSchema, CodecDeflate, sync,
		buildBlock(1, compressed.Bytes(), sync))
	rep := Scan(data)
	requireOK(t, rep)
	blk := rep.Blocks[0]
	if !blk.SyncOK || !blk.BodyInspected || blk.RecordsSampled != 1 {
		t.Fatalf("deflate block not inspected correctly: %+v", blk)
	}
}

func TestAnalyzeNormalSchema(t *testing.T) {
	info, findings := AnalyzeSchema([]byte(normalSchema), DefaultOptions())
	if len(findings) != 0 {
		t.Fatalf("normal schema findings: %v", findings)
	}
	if info.Root == nil || info.Root.Kind != KindRecord || len(info.Root.Fields) != 6 {
		t.Fatalf("unexpected compiled root: %+v", info.Root)
	}
	if info.NamedCount != 1 {
		t.Fatalf("NamedCount = %d, want 1", info.NamedCount)
	}
}

// ---------------------------------------------------------------------------
// Magic / header metadata attacks.
// ---------------------------------------------------------------------------

func TestBadMagicAndEmptyInput(t *testing.T) {
	for name, data := range map[string][]byte{
		"nil":        nil,
		"empty":      {},
		"wrong byte": []byte("Obj\x00rest-of-file"),
		"garbage":    []byte("XXXX"),
		"short":      []byte("Ob"),
	} {
		t.Run(name, func(t *testing.T) {
			rep := Scan(data)
			requireCode(t, rep, CodeBadMagic)
			if rep.OK() {
				t.Fatal("bad magic payload must be blocking")
			}
		})
	}
}

func TestHeaderMetadataVarintAttacks(t *testing.T) {
	cases := []struct {
		name string
		body []byte // bytes after the magic
		want Code
	}{
		{
			"metadata key length with overflow tenth byte",
			append([]byte{0x02}, append(bytes.Repeat([]byte{0xff}, 9), 0x02)...),
			CodeVarintOverflow,
		},
		{
			"metadata key length longer than 10 bytes",
			append([]byte{0x02}, bytes.Repeat([]byte{0xff}, 11)...),
			CodeVarintTooLong,
		},
		{
			"truncated metadata key length",
			[]byte{0x02, 0x80},
			CodeVarintTruncated,
		},
		{
			"negative metadata map block count",
			[]byte{0x01}, // zigzag(-1)
			CodeMetadataMapInvalid,
		},
	}
	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			data := append(append([]byte{}, MagicPrefix...), tc.body...)
			rep := Scan(data)
			requireCode(t, rep, tc.want)
		})
	}

	// A runaway varint in a block count is caught at block level too.
	header := buildHeader(normalSchema, CodecNull, testSync(0x02))
	rep := Scan(append(append([]byte{}, header...), bytes.Repeat([]byte{0xff}, 11)...))
	f := requireCode(t, rep, CodeVarintTooLong)
	if f.Block != 0 {
		t.Fatalf("expected block 0 finding, got block=%d", f.Block)
	}
}

func TestMissingSchemaAndDuplicateMetadataKey(t *testing.T) {
	sync := testSync(0xc0)
	withoutSchema := buildHeaderCustom(sync, metaKV{key: "avro.codec", value: []byte(CodecNull)})
	rep := Scan(withoutSchema)
	requireCode(t, rep, CodeSchemaMissing)

	duplicate := buildHeaderCustom(sync,
		metaKV{key: "avro.schema", value: []byte(normalSchema)},
		metaKV{key: "avro.schema", value: []byte(normalSchema)},
	)
	rep = Scan(duplicate)
	requireCode(t, rep, CodeMetadataMapInvalid)
}

func TestMetadataMapSplitAcrossBlocks(t *testing.T) {
	sync := testSync(0xc2)
	var header []byte
	header = append(header, MagicPrefix...)
	// First map block: one entry (avro.schema).
	header = appendLong(header, 1)
	header = appendString(header, "avro.schema")
	header = appendBytesValue(header, []byte(stringRecordSchema))
	// Second map block: one entry (avro.codec).
	header = appendLong(header, 1)
	header = appendString(header, "avro.codec")
	header = appendBytesValue(header, []byte(CodecNull))
	// Terminator.
	header = appendLong(header, 0)
	header = append(header, sync...)

	body := appendString(nil, "split-map-ok")
	data := append(header, buildBlock(1, body, sync)...)
	rep := Scan(data)
	requireOK(t, rep)
	if rep.Codec != CodecNull {
		t.Fatalf("codec = %q, want null", rep.Codec)
	}
	if len(rep.Blocks) != 1 || !rep.Blocks[0].SyncOK {
		t.Fatalf("block report: %+v", rep.Blocks)
	}
}

func TestInvalidSchemaJSON(t *testing.T) {
	data := buildHeader(`{not json`, CodecNull, testSync(0xc1))
	rep := Scan(data)
	requireCode(t, rep, CodeSchemaInvalidJSON)
}

// ---------------------------------------------------------------------------
// Schema static analysis attacks: cycles, depth, duplicate/nested unions.
// ---------------------------------------------------------------------------

func TestCyclicSchemaDetected(t *testing.T) {
	cyclicUnion := `{"type":"record","name":"Node","fields":[{"name":"child","type":["null","Node"]}]}`
	directSelf := `{"type":"record","name":"A","fields":[{"name":"a","type":"A"}]}`

	for name, schema := range map[string]string{
		"union-mediated cycle":  cyclicUnion,
		"direct self reference": directSelf,
	} {
		t.Run(name, func(t *testing.T) {
			data := buildHeader(schema, CodecNull, testSync(0x50))
			rep := Scan(data)
			f := requireCode(t, rep, CodeSchemaCycle)
			if !strings.Contains(f.Message, "Node") && !strings.Contains(f.Message, "A") {
				t.Fatalf("cycle message should name the cycle: %s", f.Message)
			}
		})
	}

	info, findings := AnalyzeSchema([]byte(directSelf), DefaultOptions())
	if len(info.Cycles) == 0 {
		t.Fatalf("AnalyzeSchema should expose cycle chains; findings=%v", findings)
	}

	// Explicit policy opt-out still validates a header-only (zero-block) file.
	opts := DefaultOptions()
	opts.AllowRecursiveSchema = true
	rep := ScanOptions(buildHeader(cyclicUnion, CodecNull, testSync(0x51)), opts)
	requireOK(t, rep)
}

// deepChainSchema builds n distinctly named records nested inline, the classic
// stack-exhaustion shape (no references/cycles, but unbounded descent).
func deepChainSchema(n int) string {
	var b strings.Builder
	for i := 0; i < n; i++ {
		fmt.Fprintf(&b, `{"type":"record","name":"R%d","fields":[{"name":"f","type":`, i)
	}
	b.WriteString(`"long"`)
	for i := 0; i < n; i++ {
		b.WriteString(`}]}`)
	}
	return b.String()
}

func TestSchemaNestingDepthLimit(t *testing.T) {
	// 120 levels: raw JSON nesting (~3n) stays under the 1024 JSON guard,
	// but compiled schema depth exceeds the default 64 limit.
	rep := Scan(buildHeader(deepChainSchema(120), CodecNull, testSync(0x60)))
	requireCode(t, rep, CodeSchemaDepthExceeded)

	// Extreme nesting is rejected by the raw JSON depth guard before decode.
	rep = Scan(buildHeader(deepChainSchema(2000), CodecNull, testSync(0x61)))
	requireCode(t, rep, CodeSchemaJSONTooDeep)

	// Raised limits accept the same moderate chain.
	opts := DefaultOptions()
	opts.MaxSchemaDepth = 500
	opts.MaxJSONNesting = 20000
	info, findings := AnalyzeSchema([]byte(deepChainSchema(120)), opts)
	if len(findings) != 0 {
		t.Fatalf("raised limits produced findings: %v", findings)
	}
	if info.MaxDepth < 120 {
		t.Fatalf("MaxDepth = %d, want >= 120", info.MaxDepth)
	}
}

func TestUnionDuplicateAndNestedBranches(t *testing.T) {
	cases := []struct {
		name   string
		schema string
		code   Code
	}{
		{"duplicate primitive branches", `["string","string"]`, CodeUnionDuplicateBranch},
		{"primitive vs object form", `["null",{"type":"null"}]`, CodeUnionDuplicateBranch},
		{
			"duplicate named branch",
			`{"type":"record","name":"Outer","fields":[
				{"name":"node","type":{"type":"record","name":"Node","fields":[{"name":"x","type":"long"}]}},
				{"name":"u","type":["Node","Node"]}]}`,
			CodeUnionDuplicateBranch,
		},
		{"nested union branch", `["string",["int","long"]]`, CodeUnionNestedUnion},
	}
	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			rep := Scan(buildHeader(tc.schema, CodecNull, testSync(0x71)))
			requireCode(t, rep, tc.code)
		})
	}
}

func TestEnumDuplicateSymbols(t *testing.T) {
	schema := `{"type":"enum","name":"Color","symbols":["RED","RED","BLUE"]}`
	rep := Scan(buildHeader(schema, CodecNull, testSync(0x72)))
	requireCode(t, rep, CodeSchemaDuplicateName)
}

// ---------------------------------------------------------------------------
// Block framing and sync marker smuggling.
// ---------------------------------------------------------------------------

func TestSyncMarkerTamperDetected(t *testing.T) {
	sync := testSync(0x70)
	good := buildHeader(normalSchema, CodecNull, sync)
	good = append(good, buildBlock(1, encodeEventAlice(), sync)...)
	good = append(good, buildBlock(1, encodeEventBob(), sync)...)

	rep := Scan(good)
	requireOK(t, rep)
	if len(rep.Blocks) != 2 || !rep.Blocks[0].SyncOK || !rep.Blocks[1].SyncOK {
		t.Fatalf("fixture should have two sync-ok blocks: %+v", rep.Blocks)
	}

	tampered := append([]byte(nil), good...)
	firstSyncOffset := rep.Blocks[0].SyncOffset
	tampered[firstSyncOffset] ^= 0xFF

	bad := Scan(tampered)
	f := requireCode(t, bad, CodeSyncMismatch)
	if f.Block != 0 || f.Offset != firstSyncOffset {
		t.Fatalf("mismatch finding location wrong: block=%d offset=%d want block=0 offset=%d",
			f.Block, f.Offset, firstSyncOffset)
	}
	if bad.Blocks[0].SyncOK {
		t.Error("block 0 must be marked SyncOK=false")
	}
	if !bad.Blocks[1].SyncOK {
		t.Error("untampered block 1 should still verify")
	}

	// Smuggling shape: the body embeds the header sync (which would fool a
	// naive sync-scanning splitter), but the authoritative tail marker is a
	// different value. Length framing + strict comparison must catch it.
	headerSync := []byte("0123456789ABCDEF")
	otherSync := []byte("FEDCBA9876543210")
	smuggleBody := appendString(nil, string(headerSync))
	smuggle := buildHeader(stringRecordSchema, CodecNull, headerSync)
	smuggle = append(smuggle, buildBlock(1, smuggleBody, otherSync)...)
	smugRep := Scan(smuggle)
	requireCode(t, smugRep, CodeSyncMismatch)
	if findCode(smugRep, CodeFieldBoundary) != nil {
		t.Fatalf("embedded-sync string body should be boundary-valid: %v", smugRep.Findings)
	}
}

func TestBlockCountSizeBounds(t *testing.T) {
	sync := testSync(0x80)
	header := buildHeader(normalSchema, CodecNull, sync)

	t.Run("negative count", func(t *testing.T) {
		block := appendLong(nil, -1)
		block = appendLong(block, 0)
		block = append(block, sync...)
		rep := Scan(append(append([]byte{}, header...), block...))
		requireCode(t, rep, CodeBlockCountInvalid)
	})

	t.Run("negative size", func(t *testing.T) {
		block := appendLong(nil, 1)
		block = appendLong(block, -1)
		rep := Scan(append(append([]byte{}, header...), block...))
		requireCode(t, rep, CodeBlockSizeInvalid)
	})

	t.Run("size beyond file", func(t *testing.T) {
		block := appendLong(nil, 1)
		block = appendLong(block, 50) // claims 50 body bytes
		block = append(block, 0x01, 0x02, 0x03, 0x04)
		block = append(block, sync...) // only 4 body bytes actually present
		rep := Scan(append(append([]byte{}, header...), block...))
		requireCode(t, rep, CodeBlockTruncated)
	})

	t.Run("sync truncated", func(t *testing.T) {
		block := appendLong(nil, 1)
		block = appendLong(block, 2)
		block = append(block, 0x00, 0x00)
		block = append(block, sync[:8]...) // only half a marker
		rep := Scan(append(append([]byte{}, header...), block...))
		requireCode(t, rep, CodeBlockTruncated)
	})
}

// ---------------------------------------------------------------------------
// Uncompressed variable-length field boundary attacks.
// ---------------------------------------------------------------------------

func TestBodyVariableLengthAttacks(t *testing.T) {
	sync := testSync(0x90)

	t.Run("huge declared string length", func(t *testing.T) {
		body := appendLong(nil, 1<<40) // valid varint, astronomic length
		data := buildContainer(stringRecordSchema, CodecNull, sync, buildBlock(1, body, sync))
		rep := Scan(data)
		f := requireCode(t, rep, CodeFieldBoundary)
		if f.Block != 0 {
			t.Fatalf("finding should reference block 0, got %d", f.Block)
		}
	})

	t.Run("zigzag negative length", func(t *testing.T) {
		body := []byte{0x01} // ZigZag(-1)
		data := buildContainer(stringRecordSchema, CodecNull, sync, buildBlock(1, body, sync))
		rep := Scan(data)
		requireCode(t, rep, CodeFieldBoundary)
	})

	t.Run("malformed varint in body", func(t *testing.T) {
		body := bytes.Repeat([]byte{0xff}, 11)
		data := buildContainer(stringRecordSchema, CodecNull, sync, buildBlock(1, body, sync))
		rep := Scan(data)
		f := requireCode(t, rep, CodeVarintTooLong)
		if f.Block != 0 {
			t.Fatalf("expected block 0, got %d", f.Block)
		}
	})

	t.Run("invalid utf8 string", func(t *testing.T) {
		body := []byte{0x02, 0xff, 0xfe} // length 2, invalid UTF-8
		data := buildContainer(stringRecordSchema, CodecNull, sync, buildBlock(1, body, sync))
		rep := Scan(data)
		requireCode(t, rep, CodeInvalidUTF8)
	})

	t.Run("trailing bytes after full record stream", func(t *testing.T) {
		body := appendString(nil, "ok")
		body = append(body, 0x00) // extra byte the schema does not consume
		data := buildContainer(stringRecordSchema, CodecNull, sync, buildBlock(1, body, sync))
		rep := Scan(data)
		requireCode(t, rep, CodeFieldBoundary)
	})
}

func TestBodyUnionAndEnumIndexBounds(t *testing.T) {
	sync := testSync(0xa0)
	unionSchema := `{"type":"record","name":"U","fields":[{"name":"u","type":["null","string"]}]}`

	badUnionBody := appendLong(nil, 5) // branch index 5, only 2 branches
	rep := Scan(buildContainer(unionSchema, CodecNull, sync, buildBlock(1, badUnionBody, sync)))
	requireCode(t, rep, CodeUnionBranchIndex)

	// branch index 1 ("string") followed by a valid string value.
	var goodUnionBody []byte
	goodUnionBody = appendLong(goodUnionBody, 1)
	goodUnionBody = appendString(goodUnionBody, "hello")
	rep = Scan(buildContainer(unionSchema, CodecNull, sync, buildBlock(1, goodUnionBody, sync)))
	requireOK(t, rep)

	enumSchema := `{"type":"record","name":"E","fields":[{"name":"e","type":{"type":"enum","name":"Color","symbols":["RED","GREEN","BLUE"]}}]}`
	badEnumBody := appendLong(nil, 9)
	rep = Scan(buildContainer(enumSchema, CodecNull, sync, buildBlock(1, badEnumBody, sync)))
	requireCode(t, rep, CodeEnumSymbolIndex)

	goodEnumBody := appendLong(nil, 2) // BLUE
	rep = Scan(buildContainer(enumSchema, CodecNull, sync, buildBlock(1, goodEnumBody, sync)))
	requireOK(t, rep)
}

func TestDecodeStepBudgetStopsAmplification(t *testing.T) {
	sync := testSync(0xb0)
	schema := `{"type":"record","name":"N","fields":[{"name":"xs","type":{"type":"array","items":"null"}}]}`
	body := appendLong(nil, 1_000_000) // million null items cost zero bytes each
	body = append(body, 0x00)          // array terminator
	data := buildContainer(schema, CodecNull, sync, buildBlock(1, body, sync))

	opts := DefaultOptions()
	opts.MaxDecodeSteps = 64
	rep := ScanOptions(data, opts)
	requireCode(t, rep, CodeDecodeBudget)
}

// ---------------------------------------------------------------------------
// Codec policy and robustness.
// ---------------------------------------------------------------------------

func TestUnknownCodecPolicy(t *testing.T) {
	sync := testSync(0xd0)
	data := buildHeader(normalSchema, "snappy", sync)
	data = append(data, buildBlock(1, []byte{0x00}, sync)...)

	rep := Scan(data)
	requireOK(t, rep) // unknown codec is a warning, framing still verified
	requireCode(t, rep, CodeUnknownCodec)
	if len(rep.Warnings()) != 1 || rep.Err() != nil {
		t.Fatalf("expected exactly one warning and nil error, got %+v", rep.Findings)
	}

	strict := DefaultOptions()
	strict.RejectUnknownCodec = true
	strictRep := ScanOptions(data, strict)
	requireCode(t, strictRep, CodeUnknownCodec)
	if strictRep.OK() {
		t.Fatal("strict codec policy must block unknown codec")
	}
}

func TestScanNeverPanicsOnMutatedAndRandomInput(t *testing.T) {
	sync := testSync(0xe0)
	good := buildHeader(normalSchema, CodecNull, sync)
	good = append(good, buildBlock(1, encodeEventAlice(), sync)...)

	// Every single-byte mutation of a valid container must be reported as a
	// finding (or pass), never as a recovered scanner panic.
	for i := 0; i < len(good); i++ {
		mutated := append([]byte(nil), good...)
		mutated[i] ^= 0x5a
		rep := Scan(mutated)
		if rep == nil {
			t.Fatalf("nil report for mutation at %d", i)
		}
		if f := findCode(rep, CodeScannerError); f != nil {
			t.Fatalf("scanner panic on mutation byte %d: %s", i, f.Message)
		}
		if i%13 == 0 {
			truncated := mutated[:len(mutated)-1]
			if f := findCode(Scan(truncated), CodeScannerError); f != nil {
				t.Fatalf("scanner panic on truncation at %d: %s", i, f.Message)
			}
		}
	}

	// Deterministic LCG random fuzz-like input.
	state := uint64(0x123456789abcdef0)
	randomBytes := func(n int) []byte {
		out := make([]byte, n)
		for i := range out {
			state = state*6364136223846793005 + 1442695040888963407
			out[i] = byte(state >> 33)
		}
		return out
	}
	for n := 0; n < 512; n += 17 {
		rep := Scan(randomBytes(n))
		if f := findCode(rep, CodeScannerError); f != nil {
			t.Fatalf("scanner panic on random input len %d: %s", n, f.Message)
		}
	}
}

func TestFindingsErrorText(t *testing.T) {
	err := Validate([]byte("not an avro file"))
	if err == nil {
		t.Fatal("expected error for garbage")
	}
	if !strings.Contains(err.Error(), string(CodeBadMagic)) {
		t.Fatalf("error text should contain code: %v", err)
	}
	var findingsErr *FindingsError
	if !errors.As(err, &findingsErr) {
		t.Fatalf("expected *FindingsError, got %T", err)
	}
}
