package tftpsec

import (
	"os"
	"path/filepath"
	"strings"
	"testing"
)

func TestValidateFilename(t *testing.T) {
	valid := []string{
		"firmware.bin",
		"firmware/v2.3/bootloader.elf",
		"FIRMWARE.BIN",
		"fw-1.2.3_rc1.img",
		"a_b/c-d.e",
		".hidden",
	}
	for _, name := range valid {
		if err := ValidateFilename(name); err != nil {
			t.Errorf("ValidateFilename(%q) unexpected error: %v", name, err)
		}
	}

	invalid := []string{
		"",
		"../etc/passwd",
		"../../etc/passwd",
		"a/../../etc/passwd",
		"/etc/passwd",
		"/firmware.bin",
		`..\..\windows\system32\config\sam`,
		`firmware\..\secret`,
		"C:/firmware.bin",
		"C:firmware.bin",
		"a\x01b",
		"a\nb",
		"a\tb",
		"a\x7fb",
		"a\x00b",
		"a/../..",
		"./..",
	}
	for _, name := range invalid {
		if err := ValidateFilename(name); err == nil {
			t.Errorf("ValidateFilename(%q) expected rejection", name)
		} else if !strings.Contains(err.Error(), "unsafe filename") {
			t.Errorf("ValidateFilename(%q) error = %v, want ErrUnsafePath wrapping", name, err)
		}
	}
}

func TestResolvePathContainment(t *testing.T) {
	root := t.TempDir()

	okCases := map[string]string{
		"firmware.bin":    filepath.Join(root, "firmware.bin"),
		"./firmware.bin":  filepath.Join(root, "firmware.bin"),
		"dir/./fw.bin":    filepath.Join(root, "dir", "fw.bin"),
		"a//b/fw.bin":     filepath.Join(root, "a", "b", "fw.bin"),
		"dir/sub/./x.bin": filepath.Join(root, "dir", "sub", "x.bin"),
	}
	for name, want := range okCases {
		got, err := ResolvePath(root, name)
		if err != nil {
			t.Errorf("ResolvePath(%q) unexpected error: %v", name, err)
			continue
		}
		if filepath.Clean(got) != filepath.Clean(want) {
			t.Errorf("ResolvePath(%q) = %q, want %q", name, got, want)
		}
		if !isInside(root, got) {
			t.Errorf("resolved path %q escapes root %q", got, root)
		}
	}

	attackNames := []string{
		"../etc/passwd",
		"../../etc/passwd",
		"a/../../../../etc/passwd",
		"/etc/passwd",
		`..\..\etc\passwd`,
		"",
		"a\x01b",
		"a/../..",
	}
	for _, name := range attackNames {
		got, err := ResolvePath(root, name)
		if err == nil {
			t.Errorf("ResolvePath(%q) unexpectedly allowed -> %q", name, got)
		}
	}
}

func isInside(root, full string) bool {
	rel, err := filepath.Rel(root, full)
	if err != nil {
		return false
	}
	return rel != ".." && !strings.HasPrefix(rel, ".."+string(filepath.Separator)) && !filepath.IsAbs(rel)
}

func TestRootFSReadWriteAndTraversal(t *testing.T) {
	root := t.TempDir()
	wantContent := []byte("secure firmware image contents")
	if err := os.WriteFile(filepath.Join(root, "firmware.bin"), wantContent, 0o644); err != nil {
		t.Fatal(err)
	}

	fsys, err := NewRootFS(root)
	if err != nil {
		t.Fatalf("NewRootFS: %v", err)
	}

	rf, err := fsys.OpenRead("firmware.bin")
	if err != nil {
		t.Fatalf("OpenRead: %v", err)
	}
	if rf.Size() != int64(len(wantContent)) {
		t.Fatalf("Size = %d, want %d", rf.Size(), len(wantContent))
	}
	buf := make([]byte, len(wantContent))
	n, err := rf.ReadAt(buf, 0)
	if err != nil && err.Error() != "EOF" {
		// ReadAt returns EOF when filling exactly; tolerate io.EOF.
		if n != len(wantContent) {
			t.Fatalf("ReadAt n=%d err=%v", n, err)
		}
	}
	if string(buf[:n]) != string(wantContent) {
		t.Fatalf("content mismatch: %q", buf[:n])
	}
	_ = rf.Close()

	wf, err := fsys.OpenWrite("out/firmware.new", 0)
	if err == nil {
		_ = wf.Close()
		t.Fatal("OpenWrite into missing subdirectory should fail")
	}
	if err := os.Mkdir(filepath.Join(root, "out"), 0o755); err != nil {
		t.Fatal(err)
	}
	wf, err = fsys.OpenWrite("out/firmware.new", 0)
	if err != nil {
		t.Fatalf("OpenWrite: %v", err)
	}
	if _, err := wf.Write([]byte("written-by-tftp")); err != nil {
		t.Fatal(err)
	}
	if err := wf.Close(); err != nil {
		t.Fatal(err)
	}
	got, err := os.ReadFile(filepath.Join(root, "out", "firmware.new"))
	if err != nil {
		t.Fatal(err)
	}
	if string(got) != "written-by-tftp" {
		t.Fatalf("written file = %q", got)
	}

	for _, attack := range []string{"../escape.bin", "/tmp/escape.bin", `..\escape.bin`} {
		if _, err := fsys.OpenRead(attack); err == nil {
			t.Errorf("OpenRead(%q) traversal allowed", attack)
		}
		if _, err := fsys.OpenWrite(attack, 0); err == nil {
			t.Errorf("OpenWrite(%q) traversal allowed", attack)
		}
	}

	// No escape file may have been created in the parent directory.
	parent := filepath.Dir(root)
	entries, _ := os.ReadDir(parent)
	for _, e := range entries {
		if strings.Contains(e.Name(), "escape") {
			t.Errorf("escape artifact found outside root: %s", e.Name())
		}
	}
}
