package avrosec_test

import (
	"bytes"
	"testing"

	"formal.local/w05-a153db41f5/avrosec"
)

// TestPublicAPIHeaderOnlyContainer exercises the importable package exactly
// as a gateway would: build a minimal valid OCF with a null root schema and
// zero blocks, then validate it through the public API.
func TestPublicAPIHeaderOnlyContainer(t *testing.T) {
	schemaJSON := []byte(`{"type":"null"}`) // 15 bytes
	var data []byte
	data = append(data, 'O', 'b', 'j', 0x01)
	data = append(data, 0x02) // metadata map block count = 1 (ZigZag)
	data = append(data, 0x16) // key length 11 -> ZigZag(11) = 22
	data = append(data, "avro.schema"...)
	data = append(data, 0x1e) // value length 15 -> ZigZag(15) = 30
	data = append(data, schemaJSON...)
	data = append(data, 0x00)                              // metadata map terminator
	data = append(data, bytes.Repeat([]byte{0x7e}, 16)...) // sync marker

	rep := avrosec.Scan(data)
	if !rep.OK() {
		t.Fatalf("header-only valid OCF rejected: %v", rep.Err())
	}
	if !rep.MagicOK || rep.Codec != "null" || len(rep.Blocks) != 0 {
		t.Fatalf("unexpected report: magic=%v codec=%q blocks=%d",
			rep.MagicOK, rep.Codec, len(rep.Blocks))
	}
	if err := avrosec.Validate(data); err != nil {
		t.Fatalf("Validate returned error for valid fixture: %v", err)
	}

	strict := avrosec.DefaultOptions()
	if strict.MaxSchemaDepth != 64 || strict.MaxSampleRecords != 32 {
		t.Fatalf("unexpected default options: %+v", strict)
	}
	if rep2 := avrosec.ScanOptions(data, strict); !rep2.OK() {
		t.Fatalf("ScanOptions with defaults rejected fixture: %v", rep2.Err())
	}

	badMagic := append([]byte(nil), data...)
	badMagic[0] = 'X'
	if err := avrosec.Validate(badMagic); err == nil {
		t.Fatal("Validate must reject a corrupted magic")
	}
}

func TestPublicAPIOptionsLimit(t *testing.T) {
	// A schema deeper than a tiny custom limit is rejected via ScanOptions.
	schema := `{"type":"record","name":"R0","fields":[{"name":"f","type":{"type":"record","name":"R1","fields":[{"name":"f","type":"long"}]}}]}`
	sync := bytes.Repeat([]byte{0x01}, 16)
	var data []byte
	data = append(data, 'O', 'b', 'j', 0x01)
	data = append(data, 0x02)
	data = append(data, 0x16)
	data = append(data, "avro.schema"...)
	// schema length encoded with the package-independent helper would need
	// varint math; instead use Scan on a fully built fixture via the package
	// is not possible here, so encode the length manually with a small loop.
	n := len(schema)
	u := uint64(2 * n) // ZigZag for non-negative length
	for u >= 0x80 {
		data = append(data, byte(u)|0x80)
		u >>= 7
	}
	data = append(data, byte(u))
	data = append(data, schema...)
	data = append(data, 0x00)
	data = append(data, sync...)

	opts := avrosec.DefaultOptions()
	opts.MaxSchemaDepth = 2
	rep := avrosec.ScanOptions(data, opts)
	if rep.OK() {
		t.Fatal("depth limit 2 must reject the nested record schema")
	}
	found := false
	for _, f := range rep.Findings {
		if f.Code == avrosec.CodeSchemaDepthExceeded {
			found = true
		}
	}
	if !found {
		t.Fatalf("expected AVRO_SCHEMA_DEPTH_EXCEEDED, findings: %+v", rep.Findings)
	}
}
