package main

import (
	"archive/zip"
	"bytes"
	"encoding/binary"
	"hash/crc32"
	"os"
	"path/filepath"
	"strings"
	"testing"
)

func makeCLIReferenceZip(t *testing.T) []byte {
	t.Helper()
	var buf bytes.Buffer
	zw := zip.NewWriter(&buf)
	w, err := zw.Create("cli/entry.txt")
	if err != nil {
		t.Fatal(err)
	}
	if _, err := w.Write([]byte("cli-audit-payload")); err != nil {
		t.Fatal(err)
	}
	if err := zw.Close(); err != nil {
		t.Fatal(err)
	}
	return buf.Bytes()
}

func TestRunAuditFileAndJSON(t *testing.T) {
	archive := makeCLIReferenceZip(t)
	path := filepath.Join(t.TempDir(), "sample.zip")
	if err := os.WriteFile(path, archive, 0o644); err != nil {
		t.Fatal(err)
	}

	var stdout bytes.Buffer
	code := run([]string{"-chunk=1", path}, bytes.NewReader(nil), &stdout)
	if code != 0 {
		t.Fatalf("run code = %d, stdout = %s", code, stdout.String())
	}
	out := stdout.String()
	if !strings.Contains(out, `"name":"cli/entry.txt"`) {
		t.Fatalf("missing entry record in output:\n%s", out)
	}
	if !strings.Contains(out, `"method":8`) || !strings.Contains(out, `"descriptor_signed":true`) {
		t.Fatalf("missing method/descriptor fields:\n%s", out)
	}
	if strings.Count(out, "\n") != 1 {
		t.Fatalf("expected one JSON line, got %d: %s", strings.Count(out, "\n"), out)
	}
}

func TestRunAuditStdinChunked(t *testing.T) {
	archive := makeCLIReferenceZip(t)
	var stdout bytes.Buffer
	code := run([]string{"-chunk=7"}, bytes.NewReader(archive), &stdout)
	if code != 0 {
		t.Fatalf("stdin run code = %d", code)
	}
	if !strings.Contains(stdout.String(), `"name":"cli/entry.txt"`) {
		t.Fatalf("unexpected output: %s", stdout.String())
	}
}

func makeEvilTraversalZip() []byte {
	name := []byte("../escape.txt")
	content := []byte("x")
	crc := crc32.ChecksumIEEE(content)
	var b []byte
	u32 := func(v uint32) {
		var x [4]byte
		binary.LittleEndian.PutUint32(x[:], v)
		b = append(b, x[:]...)
	}
	u16 := func(v uint16) {
		var x [2]byte
		binary.LittleEndian.PutUint16(x[:], v)
		b = append(b, x[:]...)
	}
	u32(0x04034b50)
	u16(20)
	u16(0x0008)
	u16(0)
	u16(0)
	u16(0x21)
	u32(crc)
	u32(1)
	u32(1)
	u16(uint16(len(name)))
	u16(0)
	b = append(b, name...)
	b = append(b, content...)
	u32(0x08074b50)
	u32(crc)
	u32(1)
	u32(1)
	return b
}

func TestRunAuditRejectsTraversal(t *testing.T) {
	var stdout bytes.Buffer
	code := run([]string{"-chunk=3"}, bytes.NewReader(makeEvilTraversalZip()), &stdout)
	if code != 1 {
		t.Fatalf("expected exit code 1 for traversal, got %d (stdout=%s)", code, stdout.String())
	}
}

func TestRunAuditMissingFile(t *testing.T) {
	var stdout bytes.Buffer
	code := run([]string{filepath.Join(t.TempDir(), "does-not-exist.zip")}, bytes.NewReader(nil), &stdout)
	if code != 2 {
		t.Fatalf("expected exit code 2 for missing file, got %d", code)
	}
}
