package xarscan_test

import (
	"bytes"
	"os"
	"os/exec"
	"path/filepath"
	"runtime"
	"strings"
	"testing"

	"formal.local/w08-a277a6c99e/xarscan"
)

// TestRealAppleXARIntegration builds an archive with the system /usr/bin/xar
// (present on macOS) and scans it. It validates compatibility with the real
// Apple TOC dialect: heap-reference TOC checksum, archived-checksum hashes,
// EA segments and symlink encoding. The test skips automatically when xar is
// unavailable or the platform is not darwin.
func TestRealAppleXARIntegration(t *testing.T) {
	if runtime.GOOS != "darwin" {
		t.Skip("system xar integration is macOS-only")
	}
	xarPath, err := exec.LookPath("xar")
	if err != nil {
		t.Skip("xar binary not available on PATH")
	}

	tmp := t.TempDir()
	root := filepath.Join(tmp, "root")
	if err := os.MkdirAll(filepath.Join(root, "dir"), 0o755); err != nil {
		t.Fatalf("mkdir root: %v", err)
	}
	if err := os.WriteFile(filepath.Join(root, "hello.txt"), []byte("hello real xar\n"), 0o644); err != nil {
		t.Fatalf("write hello: %v", err)
	}
	if err := os.WriteFile(filepath.Join(root, "dir", "nested.txt"), []byte("nested real content\n"), 0o644); err != nil {
		t.Fatalf("write nested: %v", err)
	}
	if err := os.Symlink("hello.txt", filepath.Join(root, "relink")); err != nil {
		t.Fatalf("symlink relink: %v", err)
	}
	if err := os.Symlink("/etc/hosts", filepath.Join(root, "abslink")); err != nil {
		t.Fatalf("symlink abslink: %v", err)
	}

	arcPath := filepath.Join(tmp, "real.xar")
	cmd := exec.Command(xarPath, "-c", "-f", arcPath, "root")
	cmd.Dir = tmp
	var stderr bytes.Buffer
	cmd.Stderr = &stderr
	if err := cmd.Run(); err != nil {
		t.Skipf("system xar could not create fixture: %v\nstderr: %s", err, stderr.String())
	}

	rep, err := xarscan.ScanFile(arcPath, xarscan.DefaultOptions())
	if err != nil {
		t.Fatalf("ScanFile real xar: %v", err)
	}

	// The genuine archive must pass all integrity/structural checks.
	for _, code := range []string{
		xarscan.CodeTOCChecksumMismatch,
		xarscan.CodeTOCChecksumMalformed,
		xarscan.CodeTOCDecompressFailed,
		xarscan.CodeTOCParseFailed,
		xarscan.CodeChecksumMismatch,
		xarscan.CodeChecksumMalformed,
		xarscan.CodeRangeOutOfBounds,
		xarscan.CodeRangeOverflow,
		xarscan.CodeHeapAlias,
		xarscan.CodeHeapOverlap,
		xarscan.CodeDuplicatePath,
		xarscan.CodePathTraversal,
		xarscan.CodePathAbsolute,
	} {
		requireNoCode(t, rep, code)
	}

	escape := requireCode(t, rep, xarscan.CodeSymlinkEscape)
	if !strings.Contains(escape.Message, "/etc/hosts") {
		t.Fatalf("symlink escape finding should mention /etc/hosts: %+v", escape)
	}
	for _, f := range rep.Findings {
		if f.Code == xarscan.CodeSymlinkEscape && strings.Contains(f.Path, "relink") {
			t.Fatalf("safe relative symlink relink was flagged: %+v", f)
		}
	}
	if entryByPath(rep, "root/hello.txt") == nil {
		t.Fatal("expected root/hello.txt entry in real archive")
	}
	if entryByPath(rep, "root/dir/nested.txt") == nil {
		t.Fatal("expected root/dir/nested.txt entry in real archive")
	}
}
