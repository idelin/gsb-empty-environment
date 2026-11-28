package ociaudit

import (
	"archive/tar"
	"testing"
)

func TestValidateSHA256Digest(t *testing.T) {
	valid := "sha256:" + repeatHex(64)
	if got, err := validateSHA256Digest(valid, "test"); err != nil || got != repeatHex(64) {
		t.Fatalf("valid digest rejected: got=%q err=%v", got, err)
	}

	cases := []string{
		"",
		"sha256:short",
		"md5:" + repeatHex(32),
		"sha1:" + repeatHex(40),
		"sha512:" + repeatHex(128),
		"plain-no-colon",
		"sha256:" + repeatHex(63) + "g", // 非十六进制
		"SHA256:" + repeatHex(64),       // 大写算法名
	}
	for _, digest := range cases {
		if _, err := validateSHA256Digest(digest, "test"); err == nil {
			t.Fatalf("expected rejection for digest %q", digest)
		}
	}
}

func repeatHex(n int) string {
	out := make([]byte, n)
	for i := range out {
		out[i] = 'a'
	}
	return string(out)
}

func TestBlobPathRejectsTraversal(t *testing.T) {
	if _, err := blobPath("sha256:"+repeatHex(64), "test"); err != nil {
		t.Fatalf("valid digest should map to blob path: %v", err)
	}
	if _, err := blobPath("../etc/passwd", "test"); err == nil {
		t.Fatal("expected traversal digest to be rejected")
	}
}

func TestCleanVirtualPath(t *testing.T) {
	good := map[string]string{
		"app/file":   "app/file",
		"app//file":  "app/file",
		"app/./file": "app/file",
		"app/dir/":   "app/dir",
		"a/b/c":      "a/b/c",
	}
	for in, want := range good {
		got, err := cleanVirtualPath(in, "test")
		if err != nil {
			t.Fatalf("path %q unexpectedly rejected: %v", in, err)
		}
		if got != want {
			t.Fatalf("path %q cleaned to %q, want %q", in, got, want)
		}
	}

	bad := []string{
		"",
		".",
		"/",
		"/absolute/path",
		"../escape",
		"app/../../escape",
		"app/../..",
		"C:\\windows\\system32",
		"nul\x00byte",
	}
	for _, in := range bad {
		if _, err := cleanVirtualPath(in, "test"); err == nil {
			t.Fatalf("expected unsafe path %q to be rejected", in)
		}
	}
}

func TestDecodeStrictJSONRejectsDuplicatesAndTrailing(t *testing.T) {
	type doc struct {
		Name string `json:"name"`
	}
	var d doc
	if err := decodeStrictJSON([]byte(`{"name":"a","name":"b"}`), &d, "test"); err == nil {
		t.Fatal("duplicate key must be rejected")
	}
	var d2 doc
	if err := decodeStrictJSON([]byte(`{"name":"a"} garbage`), &d2, "test"); err == nil {
		t.Fatal("trailing garbage must be rejected")
	}
	var d3 doc
	if err := decodeStrictJSON([]byte(`{"name":"a","extra":1}`), &d3, "test"); err == nil {
		t.Fatal("unknown field must be rejected")
	}
	var d4 doc
	if err := decodeStrictJSON([]byte(`{"name":"ok"}`), &d4, "test"); err != nil {
		t.Fatalf("valid document rejected: %v", err)
	}
	if d4.Name != "ok" {
		t.Fatalf("unexpected decoded value %q", d4.Name)
	}
}

func TestVirtualFSWhiteoutAndOpaque(t *testing.T) {
	fs := newVirtualFS()
	fs.upsert("a/base", &vfsNode{kind: nodeRegular, mode: 0o644, origin: 0})
	fs.upsert("a/dir/x", &vfsNode{kind: nodeRegular, mode: 0o644, origin: 0})
	fs.upsert("b/keep", &vfsNode{kind: nodeRegular, mode: 0o644, origin: 0})

	// 第二层：不透明遮蔽 a/，并单文件删除 b/keep。
	fs.applyOpaqueWhiteout("a", 1)
	fs.upsert("a/fresh", &vfsNode{kind: nodeRegular, mode: 0o644, origin: 1})
	fs.removeSubtree("b/keep")

	if fs.hasPath("a/base") || fs.hasPath("a/dir/x") {
		t.Fatal("opaque whiteout must hide lower-layer children")
	}
	if !fs.hasPath("a/fresh") {
		t.Fatal("upper-layer file under opaque dir must survive")
	}
	if fs.hasPath("b/keep") {
		t.Fatal("single-file whiteout failed to remove target")
	}
}

func TestVirtualFSResolveAbsoluteSymlink(t *testing.T) {
	fs := newVirtualFS()
	fs.upsert("app", &vfsNode{kind: nodeDir, mode: 0o755, origin: 0})
	fs.upsert("app/link", &vfsNode{kind: nodeSymlink, linkTarget: "/etc", origin: 0})

	if _, err := fs.resolve("app/link/passwd", "test"); err == nil {
		t.Fatal("absolute symlink traversal must be rejected")
	}
	if _, err := fs.resolve("app/link", "test"); err == nil {
		t.Fatal("direct resolution of absolute symlink must be rejected")
	}
}

func TestVirtualFSResolveRelativeSymlink(t *testing.T) {
	fs := newVirtualFS()
	fs.upsert("app", &vfsNode{kind: nodeDir, mode: 0o755, origin: 0})
	fs.upsert("app/etc", &vfsNode{kind: nodeDir, mode: 0o755, origin: 0})
	fs.upsert("app/cfg", &vfsNode{kind: nodeSymlink, linkTarget: "../etc", origin: 0})
	fs.upsert("app/etc/host", &vfsNode{kind: nodeRegular, mode: 0o644, origin: 0})

	got, err := fs.resolve("app/cfg/host", "test")
	if err != nil {
		t.Fatalf("legitimate relative symlink rejected: %v", err)
	}
	if got != "etc/host" {
		t.Fatalf("unexpected resolution %q", got)
	}

	// 逃出根的相对链接必须拒绝。
	fs.upsert("app/evil", &vfsNode{kind: nodeSymlink, linkTarget: "../../etc", origin: 0})
	if _, err := fs.resolve("app/evil/x", "test"); err == nil {
		t.Fatal("root-escaping relative symlink must be rejected")
	}
}

func TestValidateWhiteoutTarget(t *testing.T) {
	good := []string{"file", "name.conf", "a"}
	for _, target := range good {
		if err := validateWhiteoutTarget(target, "dir/.wh."+target, "test"); err != nil {
			t.Fatalf("valid whiteout target %q rejected: %v", target, err)
		}
	}
	bad := []string{"", ".", "..", "a/b", `a\b`, ".wh.nested"}
	for _, target := range bad {
		if err := validateWhiteoutTarget(target, "dir/.wh."+target, "test"); err == nil {
			t.Fatalf("malformed whiteout target %q must be rejected", target)
		}
	}
}

func TestApplyWhiteoutRejectsLinkAndFifo(t *testing.T) {
	fs := newVirtualFS()
	fs.upsert("app", &vfsNode{kind: nodeDir, mode: 0o755, origin: 0})

	linkHdr := &tar.Header{Name: "app/.wh.x", Typeflag: tar.TypeSymlink, Linkname: "/etc", Mode: 0o777}
	if err := applyTarEntry(fs, nil, linkHdr, 1, "test", &layerReport{}); err == nil {
		t.Fatal("symlink-disguised whiteout must be rejected")
	}

	fifoHdr := &tar.Header{Name: "app/.wh.y", Typeflag: tar.TypeFifo, Mode: 0o644}
	if err := applyTarEntry(fs, nil, fifoHdr, 1, "test", &layerReport{}); err == nil {
		t.Fatal("fifo-disguised whiteout must be rejected")
	}
}

func TestApplyTarEntryRejectsUnknownTypeflag(t *testing.T) {
	fs := newVirtualFS()
	hdr := &tar.Header{Name: "weird", Typeflag: byte(0x41), Mode: 0o644} // 'A'
	if err := applyTarEntry(fs, nil, hdr, 0, "test", &layerReport{}); err == nil {
		t.Fatal("unknown tar typeflag must not be silently skipped")
	}
}

func TestAuditUserPolicyDirect(t *testing.T) {
	a := &auditor{report: &AuditReport{}}
	for _, user := range []string{"", "0", "root", "root:0", "0:0"} {
		a.auditUserPolicy(user)
	}
	if len(a.report.Findings) != 5 {
		t.Fatalf("expected 5 root-user findings, got %d: %+v", len(a.report.Findings), a.report.Findings)
	}

	b := &auditor{report: &AuditReport{}}
	b.auditUserPolicy("1000:1000")
	b.auditUserPolicy("appuser")
	if len(b.report.Findings) != 0 {
		t.Fatalf("non-root users must not produce findings: %+v", b.report.Findings)
	}
}
