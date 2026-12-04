package nar_test

import (
	"bytes"
	"encoding/binary"
	"errors"
	"fmt"
	"testing"

	nar "formal.local/w05-cba026c175"
)

// wireBuilder emits NAR wire records exactly as specified: every string is a
// little-endian uint64 length followed by raw bytes and zero padding to an
// 8-byte boundary.
type wireBuilder struct {
	buf bytes.Buffer
}

func newWire() *wireBuilder { return &wireBuilder{} }

// str appends a canonical framed string record.
func (w *wireBuilder) str(value string) *wireBuilder {
	return w.record([]byte(value), 0, nil)
}

// bytesRecord appends a canonical framed byte-string record (used for
// file contents).
func (w *wireBuilder) bytesRecord(value []byte) *wireBuilder {
	return w.record(value, 0, nil)
}

// record appends a length-prefixed record. padFill overrides the padding
// byte and lengthOverride, when non-nil, replaces the encoded length field
// (used for overflow/truncation attack samples).
func (w *wireBuilder) record(payload []byte, padFill byte, lengthOverride *uint64) *wireBuilder {
	var lengthPrefix [8]byte
	length := uint64(len(payload))
	if lengthOverride != nil {
		length = *lengthOverride
	}
	binary.LittleEndian.PutUint64(lengthPrefix[:], length)
	w.buf.Write(lengthPrefix[:])
	w.buf.Write(payload)
	if lengthOverride == nil {
		pad := (8 - len(payload)%8) % 8
		w.buf.Write(bytes.Repeat([]byte{padFill}, pad))
	}
	return w
}

// u64 appends a raw little-endian uint64.
func (w *wireBuilder) u64(value uint64) *wireBuilder {
	var prefix [8]byte
	binary.LittleEndian.PutUint64(prefix[:], value)
	w.buf.Write(prefix[:])
	return w
}

// raw appends literal bytes.
func (w *wireBuilder) raw(data []byte) *wireBuilder {
	w.buf.Write(data)
	return w
}

// padding appends n padding bytes filled with fill.
func (w *wireBuilder) padding(n int, fill byte) *wireBuilder {
	w.buf.Write(bytes.Repeat([]byte{fill}, n))
	return w
}

func (w *wireBuilder) bytes() []byte { return w.buf.Bytes() }

func (w *wireBuilder) len() int { return w.buf.Len() }

// nodeEmitter writes a complete node (including its outer parentheses).
type nodeEmitter func(w *wireBuilder)

func openNode(w *wireBuilder) *wireBuilder  { return w.str("(") }
func closeNode(w *wireBuilder) *wireBuilder { return w.str(")") }

func regularNode(content []byte, executable bool) nodeEmitter {
	return func(w *wireBuilder) {
		w.str("(").str("type").str("regular")
		if executable {
			w.str("executable").str("")
		}
		w.str("contents").bytesRecord(content)
		w.str(")")
	}
}

func symlinkNode(target string) nodeEmitter {
	return func(w *wireBuilder) {
		w.str("(").str("type").str("symlink").str("target").str(target).str(")")
	}
}

type dirEntry struct {
	name string
	node nodeEmitter
}

func entry(name string, node nodeEmitter) dirEntry {
	return dirEntry{name: name, node: node}
}

// directoryNode emits a directory node whose entries are already in the
// desired (possibly deliberately wrong) order.
func directoryNode(entries ...dirEntry) nodeEmitter {
	return func(w *wireBuilder) {
		w.str("(").str("type").str("directory")
		for _, item := range entries {
			w.str("entry").str("(").str("name").str(item.name).str("node")
			item.node(w)
			w.str(")")
		}
		w.str(")")
	}
}

// archive wraps a root node with the fixed magic string.
func archive(root nodeEmitter) []byte {
	w := newWire()
	w.str("nix-archive-1")
	root(w)
	return w.bytes()
}

// fullTree builds a realistic, fully valid archive used by the happy-path
// and report tests. Names are already in strict byte order.
func fullTree() []byte {
	return archive(directoryNode(
		entry("a.txt", regularNode([]byte("hello\n"), false)),
		entry("bin", directoryNode(
			entry("tool", regularNode([]byte("#!/bin/sh\necho hi\n"), true)),
		)),
		entry("d", directoryNode(
			entry("f", regularNode([]byte("file-in-d\n"), false)),
			entry("sub", directoryNode(
				entry("deep", regularNode([]byte("deep-content"), false)),
			)),
		)),
		entry("link-to-a", symlinkNode("a.txt")),
		entry("link-to-dir", symlinkNode("d")),
		entry("links", directoryNode(
			entry("deep", directoryNode(
				entry("deep-up", symlinkNode("../../a.txt")),
			)),
			entry("up-to-a", symlinkNode("../a.txt")),
		)),
	))
}

func requireValid(t *testing.T, data []byte) *nar.Report {
	t.Helper()
	report, err := nar.ValidateBytes(data)
	if err != nil {
		t.Fatalf("expected archive to validate, got error: %v\nbytes: %x", err, data)
	}
	if report == nil || report.Root == nil {
		t.Fatal("ValidateBytes returned nil report or root")
	}
	return report
}

func requireCode(t *testing.T, err error, want nar.Code) *nar.Violation {
	t.Helper()
	if err == nil {
		t.Fatalf("expected violation code %q, but validation succeeded", want)
	}
	violation, ok := nar.AsViolation(err)
	if !ok {
		t.Fatalf("expected *nar.Violation with code %q, got %T: %v", want, err, err)
	}
	if violation.Code != want {
		t.Fatalf("expected violation code %q, got %q at offset %d: %v",
			want, violation.Code, violation.Offset, err)
	}
	if !errors.Is(err, nar.ErrInvalid) {
		t.Fatalf("violation %q should wrap nar.ErrInvalid", violation.Code)
	}
	if violation.Offset < 0 {
		t.Fatalf("violation %q should carry a non-negative offset", violation.Code)
	}
	return violation
}

// requireCodeBytes validates data and asserts the resulting violation code.
func requireCodeBytes(t *testing.T, data []byte, want nar.Code) *nar.Violation {
	t.Helper()
	_, err := nar.ValidateBytes(data)
	return requireCode(t, err, want)
}

// mustFind locates the first occurrence of needle in data and returns its
// offset; it fails the test when absent.
func mustIndex(t *testing.T, data, needle []byte) int {
	t.Helper()
	index := bytes.Index(data, needle)
	if index < 0 {
		t.Fatalf("expected byte pattern %x in archive, not found", needle)
	}
	return index
}

func hexString(data []byte) string { return fmt.Sprintf("%x", data) }
