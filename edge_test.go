package nar_test

import (
	"errors"
	"io"
	"os"
	"path/filepath"
	"testing"

	nar "formal.local/w05-cba026c175"
)

// failReader returns a fixed number of bytes and then a non-EOF I/O error,
// simulating a broken upstream stream.
type failReader struct {
	data []byte
	used int
	err  error
}

func (r *failReader) Read(p []byte) (int, error) {
	if r.used >= len(r.data) {
		return 0, r.err
	}
	n := copy(p, r.data[r.used:])
	r.used += n
	return n, nil
}

func TestReaderIOErrorClassified(t *testing.T) {
	boom := errors.New("upstream connection reset")

	// Failure before any byte: the length-prefix read surfaces CodeIO.
	_, err := nar.Validate(&failReader{err: boom})
	requireCode(t, err, nar.CodeIO)

	// Failure after the magic record but mid-stream: also a classified IO
	// violation rather than a panic or a raw leak.
	good := archive(directoryNode(entry("foo", regularNode([]byte("hi\n"), false))))
	_, err = nar.Validate(&failReader{data: good[:40], err: boom})
	code := nar.CodeOf(err)
	if code != nar.CodeIO && code != nar.CodeTruncated {
		t.Fatalf("expected CodeIO or CodeTruncated for broken reader, got %q: %v", code, err)
	}
}

func TestValidateFileOnDirectory(t *testing.T) {
	dir := t.TempDir()
	_, err := nar.ValidateFile(dir)
	if err == nil {
		t.Fatal("ValidateFile on a directory should fail")
	}
	if code := nar.CodeOf(err); code != nar.CodeIO && code != nar.CodeTruncated {
		t.Fatalf("directory read should map to IO/truncated, got %q: %v", code, err)
	}

	// A readable file with garbage content yields a normal violation.
	path := filepath.Join(dir, "garbage.nar")
	wrongMagic := newWire().str("not-the-nar-magic").bytes()
	if err := os.WriteFile(path, wrongMagic, 0o600); err != nil {
		t.Fatal(err)
	}
	if _, err := nar.ValidateFile(path); nar.CodeOf(err) != nar.CodeMagic {
		t.Fatalf("garbage file should fail with bad-magic, got %v", err)
	}
}

func TestWalkErrorPropagationAndNilSafety(t *testing.T) {
	report := requireValid(t, fullTree())

	wantErr := errors.New("stop walk")
	err := report.Root.Walk(func(node *nar.Node) error {
		if node.Path == "bin" {
			return wantErr
		}
		return nil
	})
	if !errors.Is(err, wantErr) {
		t.Fatalf("Walk should propagate the visitor error, got %v", err)
	}

	var nilReport *nar.Report
	if got := nilReport.Find("anything"); got != nil {
		t.Fatal("nil Report.Find should return nil")
	}
	var nilNode *nar.Node
	if err := nilNode.Walk(func(*nar.Node) error {
		t.Fatal("visitor must not be called on nil node")
		return nil
	}); err != nil {
		t.Fatalf("nil Node.Walk should return nil, got %v", err)
	}
	if nilNode.Find("x") != nil {
		t.Fatal("nil Node.Find should return nil")
	}

	// io.Reader returning io.EOF immediately is an empty stream -> truncated.
	if _, err := nar.Validate(io.MultiReader()); nar.CodeOf(err) != nar.CodeTruncated {
		t.Fatalf("empty reader should be truncated, got %v", err)
	}
}
