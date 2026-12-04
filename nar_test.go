package nar_test

import (
	"bytes"
	"errors"
	"fmt"
	"io"
	"os"
	"path/filepath"
	"strings"
	"testing"

	nar "formal.local/w05-cba026c175"
)

// goldenMinimalHex is the byte-exact encoding of:
//
//	nix-archive-1
//	( type directory
//	  entry ( name foo node ( type regular contents "hi\n" ) )
//	)
//
// It is independently produced by a minimal framing encoder and pins the
// marker sequence, little-endian lengths and zero padding layout.
const goldenMinimalHex = "" +
	"0d00000000000000" + "6e69782d617263686976652d31" + "000000" +
	"0100000000000000" + "28" + "00000000000000" +
	"0400000000000000" + "74797065" + "00000000" +
	"0900000000000000" + "6469726563746f7279" + "00000000000000" +
	"0500000000000000" + "656e747279" + "000000" +
	"0100000000000000" + "28" + "00000000000000" +
	"0400000000000000" + "6e616d65" + "00000000" +
	"0300000000000000" + "666f6f" + "0000000000" +
	"0400000000000000" + "6e6f6465" + "00000000" +
	"0100000000000000" + "28" + "00000000000000" +
	"0400000000000000" + "74797065" + "00000000" +
	"0700000000000000" + "726567756c6172" + "00" +
	"0800000000000000" + "636f6e74656e7473" +
	"0300000000000000" + "68690a" + "0000000000" +
	"0100000000000000" + "29" + "00000000000000" +
	"0100000000000000" + "29" + "00000000000000" +
	"0100000000000000" + "29" + "00000000000000"

func TestGoldenWireEncoding(t *testing.T) {
	data := archive(directoryNode(entry("foo", regularNode([]byte("hi\n"), false))))
	if got := hexString(data); got != goldenMinimalHex {
		t.Fatalf("wire encoding drift:\n got %s\nwant %s", got, goldenMinimalHex)
	}
	if len(data) != 288 {
		t.Fatalf("golden archive length = %d, want 288", len(data))
	}

	// The golden bytes themselves must validate.
	report := requireValid(t, mustDecodeHex(t, goldenMinimalHex))
	if report.DirectoryCount != 1 || report.RegularCount != 1 {
		t.Fatalf("unexpected counts: dirs=%d regular=%d symlinks=%d",
			report.DirectoryCount, report.RegularCount, report.SymlinkCount)
	}
	foo := report.Find("foo")
	if foo == nil || foo.Kind != nar.KindRegular || foo.Size != 3 || foo.Executable {
		t.Fatalf("unexpected foo node: %+v", foo)
	}
	if report.Consumed != int64(len(data)) {
		t.Fatalf("Consumed=%d, want %d", report.Consumed, len(data))
	}
}

func mustDecodeHex(tb testing.TB, s string) []byte {
	tb.Helper()
	if len(s)%2 != 0 {
		tb.Fatal("odd hex length")
	}
	out := make([]byte, len(s)/2)
	for i := 0; i < len(s); i += 2 {
		var value byte
		for _, c := range s[i : i+2] {
			value <<= 4
			switch {
			case c >= '0' && c <= '9':
				value |= byte(c - '0')
			case c >= 'a' && c <= 'f':
				value |= byte(c - 'a' + 10)
			default:
				tb.Fatalf("bad hex char %q", c)
			}
		}
		out[i/2] = value
	}
	return out
}

func TestValidateFullCanonicalTree(t *testing.T) {
	data := fullTree()
	report := requireValid(t, data)

	// root, bin, d, d/sub, links and links/deep.
	if report.DirectoryCount != 6 {
		t.Fatalf("DirectoryCount=%d, want 6", report.DirectoryCount)
	}
	if report.RegularCount != 4 { // a.txt, bin/tool, d/f, d/sub/deep
		t.Fatalf("RegularCount=%d, want 4", report.RegularCount)
	}
	if report.SymlinkCount != 4 { // link-to-a, link-to-dir, links/up-to-a, links/deep-up
		t.Fatalf("SymlinkCount=%d, want 4", report.SymlinkCount)
	}
	// Deepest directory is d/sub at depth 2 (root depth 0).
	if report.MaxDepth != 2 {
		t.Fatalf("MaxDepth=%d, want 2", report.MaxDepth)
	}

	tool := report.Find("bin/tool")
	if tool == nil || !tool.Executable || tool.Size != int64(len("#!/bin/sh\necho hi\n")) {
		t.Fatalf("bin/tool not found or wrong metadata: %+v", tool)
	}
	if got := report.Find("a.txt"); got == nil || got.Kind != nar.KindRegular {
		t.Fatal("a.txt missing")
	}
	if got := report.Find("links/up-to-a"); got == nil || got.Target != "../a.txt" {
		t.Fatalf("links/up-to-a unexpected: %+v", got)
	}
	if got := report.Find("links/deep/deep-up"); got == nil || got.Target != "../../a.txt" {
		t.Fatalf("links/deep/deep-up unexpected: %+v", got)
	}

	// Root entries must be exposed in verified wire order.
	wantNames := []string{"a.txt", "bin", "d", "link-to-a", "link-to-dir", "links"}
	if len(report.Root.Entries) != len(wantNames) {
		t.Fatalf("root entries=%d, want %d", len(report.Root.Entries), len(wantNames))
	}
	for i, want := range wantNames {
		if report.Root.Entries[i].Name != want {
			t.Fatalf("root entry %d = %q, want %q", i, report.Root.Entries[i].Name, want)
		}
	}

	// Walk must visit every node exactly once and expose paths.
	visited := map[string]bool{}
	err := report.Root.Walk(func(node *nar.Node) error {
		if visited[node.Path] {
			return fmt.Errorf("duplicate visit of %q", node.Path)
		}
		visited[node.Path] = true
		return nil
	})
	if err != nil {
		t.Fatal(err)
	}
	if len(visited) != 14 { // 6 dirs + 4 files + 4 symlinks
		t.Fatalf("Walk visited %d nodes, want 14", len(visited))
	}
	if report.Find("does/not/exist") != nil {
		t.Fatal("Find returned a node for a missing path")
	}
}

func TestValidateEmptyDirectoryAndEmptyContents(t *testing.T) {
	// Root directory with no entries.
	emptyDir := archive(directoryNode())
	report := requireValid(t, emptyDir)
	if report.Root.Kind != nar.KindDirectory || len(report.Root.Entries) != 0 {
		t.Fatalf("empty root directory unexpected: %+v", report.Root)
	}
	if report.DirectoryCount != 1 || report.Consumed != int64(len(emptyDir)) {
		t.Fatalf("counts/consumed wrong: %+v", report)
	}

	// A regular file with zero-length contents and no executable bit.
	zeroFile := archive(directoryNode(entry("empty", regularNode(nil, false))))
	report = requireValid(t, zeroFile)
	empty := report.Find("empty")
	if empty == nil || empty.Size != 0 || empty.Executable {
		t.Fatalf("empty file node wrong: %+v", empty)
	}
}

func TestValidateRootRegularAndRootSymlink(t *testing.T) {
	// The grammar allows the single root node to be a regular file.
	rootRegular := archive(regularNode([]byte("root-file"), true))
	report := requireValid(t, rootRegular)
	if report.Root.Kind != nar.KindRegular || report.Root.Size != 9 || !report.Root.Executable {
		t.Fatalf("root regular unexpected: %+v", report.Root)
	}

	// A root symlink with a dangling but in-root relative target is accepted:
	// dangling links are not escape/cycle conditions for a static gate.
	rootLink := archive(symlinkNode("missing-target"))
	report = requireValid(t, rootLink)
	if report.Root.Kind != nar.KindSymlink || report.Root.Target != "missing-target" {
		t.Fatalf("root symlink unexpected: %+v", report.Root)
	}
}

func TestValidateStreamingReaderAndFile(t *testing.T) {
	data := fullTree()

	// Validate accepts arbitrary io.Reader values, not only byte slices.
	report, err := nar.Validate(bytes.NewReader(data))
	if err != nil {
		t.Fatalf("Validate(bytes.Reader) failed: %v", err)
	}
	if report.Consumed != int64(len(data)) {
		t.Fatalf("Consumed=%d want %d", report.Consumed, len(data))
	}

	// ValidateFile round-trips through a real file in the temp directory.
	path := filepath.Join(t.TempDir(), "sample.nar")
	if err := os.WriteFile(path, data, 0o600); err != nil {
		t.Fatal(err)
	}
	fileReport, err := nar.ValidateFile(path)
	if err != nil {
		t.Fatalf("ValidateFile failed: %v", err)
	}
	if fileReport.RegularCount != report.RegularCount {
		t.Fatal("ValidateFile report differs from ValidateBytes")
	}

	if _, err := nar.ValidateFile(filepath.Join(t.TempDir(), "nope.nar")); err == nil {
		t.Fatal("ValidateFile on missing path should fail")
	}

	if _, err := nar.Validate(nil); err == nil {
		t.Fatal("Validate(nil) should fail")
	}
}

func TestValidateLargeUnalignedContentsStreamed(t *testing.T) {
	// Length 1,000,003 is not 8-aligned; exercises chunked content reads and
	// the 5-byte zero padding after a large payload.
	content := bytes.Repeat([]byte("abcdefgh"), 125001)[:1000003]
	data := archive(directoryNode(entry("big", regularNode(content, false))))
	report := requireValid(t, data)
	big := report.Find("big")
	if big == nil || big.Size != int64(len(content)) {
		t.Fatalf("big size=%d want %d", big.Size, len(content))
	}
	if report.Consumed != int64(len(data)) {
		t.Fatalf("consumed mismatch")
	}
}

func TestValidByteOrderSemantics(t *testing.T) {
	// Raw byte ordering: uppercase (0x41) sorts before lowercase (0x61),
	// and UTF-8 high bytes (0xC3...) sort after ASCII. Backslash is a legal
	// Unix filename byte.
	data := archive(directoryNode(
		entry("A", regularNode(nil, false)),
		entry("a", regularNode(nil, false)),
		entry(`back\slash`, regularNode(nil, false)),
		entry("café", regularNode(nil, false)),
	))
	requireValid(t, data)
}

// ---------------------------------------------------------------------------
// Framing and marker attacks
// ---------------------------------------------------------------------------

func TestBadMagic(t *testing.T) {
	// Wrong magic string.
	bad := newWire().str("nix-archive-2").str("(").str("type").str("directory").str(")").bytes()
	v := requireCodeBytes(t, bad, nar.CodeMagic)
	if v.Offset != 0 {
		t.Fatalf("magic violation offset=%d, want 0", v.Offset)
	}

	// Magic length prefix truncated.
	truncated := []byte{0x0d, 0x00, 0x00}
	requireCodeBytes(t, truncated, nar.CodeTruncated)

	// Empty stream.
	requireCodeBytes(t, nil, nar.CodeTruncated)
}

func TestNonZeroPaddingRejected(t *testing.T) {
	// Attack 1: the padding bytes of the very first magic record carry
	// smuggled non-zero data. Magic "nix-archive-1" (len 13) needs 3 pad
	// bytes at offsets 21..23; plant a marker byte in the last pad position.
	data := archive(directoryNode(entry("foo", regularNode([]byte("hi\n"), false))))
	if len(data) != 288 {
		t.Fatalf("sanity: golden length changed to %d", len(data))
	}
	// Direct, explicit padding-smuggling samples with deterministic layout.
	t.Run("magic padding smuggled", func(t *testing.T) {
		w := newWire()
		w.record([]byte("nix-archive-1"), 0x41, nil) // all 3 pad bytes = 'A'
		w.str("(").str("type").str("directory").str(")")
		v := requireCodeBytes(t, w.bytes(), nar.CodePadding)
		if v.Offset < 21 || v.Offset > 23 {
			t.Fatalf("padding violation offset=%d outside magic padding [21,23]", v.Offset)
		}
	})

	t.Run("single padding byte nonzero after marker", func(t *testing.T) {
		// Build the minimal golden archive then corrupt one padding byte of
		// the "type" record inside the root node. The root "(" record is at
		// offset 24 (len prefix) with '(' at 32 and padding 33..39; the
		// "type" length prefix starts at 40, "type" bytes at 48..51 and its
		// 4 padding bytes occupy 52..55.
		corrupt := append([]byte(nil), data...)
		corrupt[54] = 0x01 // middle padding byte of "type"
		v := requireCodeBytes(t, corrupt, nar.CodePadding)
		if v.Offset != 54 {
			t.Fatalf("offset=%d, want 54", v.Offset)
		}
	})

	t.Run("padding after file contents", func(t *testing.T) {
		// In the golden layout the contents payload "hi\n" record starts at
		// offset 216? Locate the content length prefix via the known bytes.
		// Find the 8-byte length 3 immediately followed by "hi\n".
		needle := append(append(make([]byte, 0, 11),
			0x03, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00), []byte("hi\n")...)
		idx := mustIndex(t, data, needle)
		padStart := idx + 8 + 3
		corrupt := append([]byte(nil), data...)
		corrupt[padStart+2] = 0x7f // one of the five content padding bytes
		v := requireCodeBytes(t, corrupt, nar.CodePadding)
		if v.Offset != int64(padStart+2) {
			t.Fatalf("offset=%d, want %d", v.Offset, padStart+2)
		}
	})

	t.Run("padding smuggled in one-char marker record", func(t *testing.T) {
		// A str("(") record normally has seven zero padding bytes; hiding a
		// payload there must be detected even though the length says 1.
		w := newWire()
		w.str("nix-archive-1")
		w.u64(1).raw([]byte("(")).padding(7, 0x58) // padding carries 'X'
		w.str("type").str("directory").str(")")
		requireCodeBytes(t, w.bytes(), nar.CodePadding)
	})
}

func TestLengthOverflowAndTruncation(t *testing.T) {
	t.Run("max uint64 length rejected as overflow", func(t *testing.T) {
		// The canonical magic record occupies 24 bytes; the rogue length
		// prefix therefore starts at offset 24.
		w := newWire().str("nix-archive-1").u64(mathMaxUint64)
		v := requireCodeBytes(t, w.bytes(), nar.CodeLengthOverflow)
		if v.Offset != 24 {
			t.Fatalf("overflow offset=%d, want 24", v.Offset)
		}
	})

	t.Run("CVE-style 2^64-8 length", func(t *testing.T) {
		w := newWire().str("nix-archive-1").u64(1<<64 - 8).raw([]byte("x"))
		v := requireCodeBytes(t, w.bytes(), nar.CodeLengthOverflow)
		if v.Offset != 24 {
			t.Fatalf("overflow offset=%d, want 24", v.Offset)
		}
	})

	t.Run("high bit length rejected", func(t *testing.T) {
		w := newWire().str("nix-archive-1").u64(1 << 63)
		requireCodeBytes(t, w.bytes(), nar.CodeLengthOverflow)
	})

	t.Run("declared length exceeds payload", func(t *testing.T) {
		// Name record claims 100 bytes but only "foo" follows.
		w := newWire()
		w.str("nix-archive-1")
		w.str("(").str("type").str("directory")
		w.str("entry").str("(").str("name")
		w.u64(100).raw([]byte("foo"))
		requireCodeBytes(t, w.bytes(), nar.CodeTruncated)
	})

	t.Run("truncated length prefix", func(t *testing.T) {
		data := archive(directoryNode(entry("foo", regularNode([]byte("hi\n"), false))))
		requireCodeBytes(t, data[:len(data)-30], nar.CodeTruncated)
	})

	t.Run("contents truncated mid-payload", func(t *testing.T) {
		// Declare 100 content bytes but supply only 10.
		w := newWire()
		w.str("nix-archive-1")
		w.str("(").str("type").str("regular")
		w.str("contents")
		w.u64(100).raw(bytes.Repeat([]byte("z"), 10))
		requireCodeBytes(t, w.bytes(), nar.CodeTruncated)
	})

	t.Run("content padding truncated", func(t *testing.T) {
		// Content length 1 => 7 padding bytes required; provide only 2.
		w := newWire()
		w.str("nix-archive-1")
		w.str("(").str("type").str("regular").str("contents")
		w.u64(1).raw([]byte("x")).padding(2, 0)
		requireCodeBytes(t, w.bytes(), nar.CodeTruncated)
	})

	t.Run("file contents length overflow", func(t *testing.T) {
		w := newWire()
		w.str("nix-archive-1")
		w.str("(").str("type").str("regular").str("contents")
		w.u64(mathMaxUint64)
		requireCodeBytes(t, w.bytes(), nar.CodeLengthOverflow)
	})
}

const mathMaxUint64 = ^uint64(0)

func TestTrailingGarbageRejected(t *testing.T) {
	valid := archive(directoryNode(entry("foo", regularNode([]byte("hi\n"), false))))

	for _, extra := range [][]byte{
		{0x00},
		{'X'},
		{0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
		newWire().str("extra-string").bytes(),
		[]byte("GARBAGE_AFTER_ROOT"),
	} {
		t.Run(fmt.Sprintf("extra-%x", extra[:min(4, len(extra))]), func(t *testing.T) {
			data := append(append([]byte(nil), valid...), extra...)
			v := requireCodeBytes(t, data, nar.CodeTrailing)
			if v.Offset != int64(len(valid)) {
				t.Fatalf("trailing offset=%d, want %d", v.Offset, len(valid))
			}
		})
	}
}

func min(a, b int) int {
	if a < b {
		return a
	}
	return b
}

func TestMarkerSequenceEnforced(t *testing.T) {
	cases := map[string][]byte{
		"missing opening paren": newWire().
			str("nix-archive-1").str("type").str("directory").str(")").bytes(),
		"wrong type key": newWire().
			str("nix-archive-1").str("(").str("typ").str("directory").str(")").bytes(),
		"unknown node type": newWire().
			str("nix-archive-1").str("(").str("type").str("fifo").str(")").bytes(),
		"directory body has bare name token": newWire().
			str("nix-archive-1").str("(").str("type").str("directory").
			str("bare-name").str(")").bytes(),
		"entry missing open paren": func() []byte {
			w := newWire()
			w.str("nix-archive-1").str("(").str("type").str("directory")
			w.str("entry")
			// The entry's opening "(" marker is omitted; "name" is where
			// the parser expects that parenthesis.
			w.str("name").str("x").str("node")
			regularNode([]byte("y"), false)(w)
			w.str(")").str(")")
			return w.bytes()
		}(),
		"entry missing name marker": archive(directoryNode()), // placeholder replaced below
		"regular executable nonempty value": func() []byte {
			w := newWire()
			w.str("nix-archive-1").str("(").str("type").str("regular")
			w.str("executable").str("not-empty")
			w.str("contents").bytesRecord([]byte("x"))
			w.str(")")
			return w.bytes()
		}(),
		"regular unknown key": func() []byte {
			w := newWire()
			w.str("nix-archive-1").str("(").str("type").str("regular")
			w.str("xattr").str("value")
			w.str("contents").bytesRecord([]byte("x"))
			w.str(")")
			return w.bytes()
		}(),
		"symlink missing target marker": newWire().
			str("nix-archive-1").str("(").str("type").str("symlink").str(")").bytes(),
		"unbalanced extra close": func() []byte {
			data := archive(directoryNode())
			return append(data, mustDecodeHex(t, "01000000000000002900000000000000")...)
		}(),
	}

	// Build the "entry missing name marker" case explicitly: entry ( <name> ...
	// where the "name" keyword is omitted.
	cases["entry missing name marker"] = func() []byte {
		w := newWire()
		w.str("nix-archive-1")
		w.str("(").str("type").str("directory")
		w.str("entry").str("(")
		w.str("x") // this stands where str("name") marker is expected
		w.str("node")
		regularNode([]byte("y"), false)(w)
		w.str(")").str(")")
		return w.bytes()
	}()

	for name, data := range cases {
		t.Run(name, func(t *testing.T) {
			code := nar.CodeSyntax
			if name == "unbalanced extra close" {
				code = nar.CodeTrailing // the extra ")" record is garbage after root
			}
			requireCodeBytes(t, data, code)
		})
	}
}

func TestIllegalEntryNames(t *testing.T) {
	illegal := []string{
		"",
		".",
		"..",
		"a/b",
		"/abs",
		"a/b/c",
		"a\x00b",
		"\x00",
	}
	for _, name := range illegal {
		t.Run(fmt.Sprintf("name=%q", name), func(t *testing.T) {
			data := archive(directoryNode(entry(name, regularNode(nil, false))))
			requireCodeBytes(t, data, nar.CodeName)
		})
	}

	// A name containing a NUL inside a longer string is rejected even though
	// the framing is otherwise intact.
	data := archive(directoryNode(entry("ok\x00evil", symlinkNode("x"))))
	requireCodeBytes(t, data, nar.CodeName)
}

func TestEntryOrderingAndDuplicates(t *testing.T) {
	t.Run("out of order", func(t *testing.T) {
		data := archive(directoryNode(
			entry("b", regularNode(nil, false)),
			entry("a", regularNode(nil, false)),
		))
		v := requireCodeBytes(t, data, nar.CodeOrder)
		if !strings.Contains(v.Detail, "b") || !strings.Contains(v.Detail, "a") {
			t.Fatalf("order detail should name both entries: %q", v.Detail)
		}
	})

	t.Run("duplicate adjacent", func(t *testing.T) {
		data := archive(directoryNode(
			entry("a", regularNode(nil, false)),
			entry("a", regularNode(nil, false)),
		))
		requireCodeBytes(t, data, nar.CodeDuplicate)
	})

	t.Run("duplicate after sorted prefix", func(t *testing.T) {
		data := archive(directoryNode(
			entry("a", regularNode(nil, false)),
			entry("b", regularNode(nil, false)),
			entry("b", regularNode(nil, false)),
		))
		requireCodeBytes(t, data, nar.CodeDuplicate)
	})

	t.Run("byte order not case insensitive", func(t *testing.T) {
		// "a" (0x61) before "A" (0x41) is descending in raw bytes.
		data := archive(directoryNode(
			entry("a", regularNode(nil, false)),
			entry("A", regularNode(nil, false)),
		))
		requireCodeBytes(t, data, nar.CodeOrder)
	})

	t.Run("order enforced independently per directory", func(t *testing.T) {
		// Outer order is fine; the nested directory is unsorted.
		data := archive(directoryNode(
			entry("z", directoryNode(
				entry("y", regularNode(nil, false)),
				entry("x", regularNode(nil, false)),
			)),
		))
		v := requireCodeBytes(t, data, nar.CodeOrder)
		if v.Path != "z" {
			t.Fatalf("violation path=%q, want z", v.Path)
		}
	})
}

// ---------------------------------------------------------------------------
// Symlink escape and cycle attacks
// ---------------------------------------------------------------------------

func TestSymlinkEscapeRejected(t *testing.T) {
	escapeCases := []struct {
		name   string
		parent []dirEntry // entries surrounding the malicious link
		link   dirEntry
	}{
		{
			name: "root level dotdot absolute-ish traversal",
			link: entry("evil", symlinkNode("../../../../etc/passwd")),
		},
		{
			name: "absolute target",
			link: entry("evil", symlinkNode("/etc/passwd")),
		},
		{
			name: "nested dotdot escapes",
			parent: []dirEntry{
				entry("dir", directoryNode(
					entry("evil", symlinkNode("../../../../etc/passwd")),
				)),
			},
		},
		{
			name: "sneaky lexical traversal",
			parent: []dirEntry{
				entry("a", directoryNode(
					entry("b", directoryNode(
						entry("link", symlinkNode("../../../../outside")),
					)),
				)),
			},
		},
		{
			name: "nul in target",
			link: entry("evil", symlinkNode("/etc/passwd\x00.png")),
		},
	}

	for _, tc := range escapeCases {
		t.Run(tc.name, func(t *testing.T) {
			var entries []dirEntry
			if tc.parent != nil {
				entries = append(entries, tc.parent...)
			}
			if tc.link.name != "" && tc.link.node != nil {
				// For nested cases the malicious link lives inside parent.
				if tc.parent == nil {
					entries = append(entries, tc.link)
				}
			}
			data := archive(directoryNode(entries...))
			requireCodeBytes(t, data, nar.CodeSymlinkEscape)
		})
	}

	t.Run("safe in-root traversals accepted", func(t *testing.T) {
		data := archive(directoryNode(
			entry("dir", directoryNode(
				entry("file", regularNode([]byte("x"), false)),
				entry("lexical", symlinkNode("file/../file")),
				entry("nested", directoryNode(
					entry("deep-link", symlinkNode("../../target")),
				)),
				entry("up", symlinkNode("../target")),
			)),
			entry("root-link", symlinkNode("./target")),
			entry("target", regularNode([]byte("ok"), false)),
		))
		report := requireValid(t, data)
		if report.Find("dir/up").Target != "../target" {
			t.Fatal("dir/up target mismatch")
		}
		if report.Find("dir/nested/deep-link").Target != "../../target" {
			t.Fatal("dir/nested/deep-link target mismatch")
		}
	})

	t.Run("absolute targets allowed only with explicit option", func(t *testing.T) {
		data := archive(directoryNode(entry("abs", symlinkNode("/nix/store/abc-bin/bin/tool"))))
		if _, err := nar.ValidateBytes(data); nar.CodeOf(err) != nar.CodeSymlinkEscape {
			t.Fatalf("default strict mode should reject absolute target, got %v", err)
		}
		report, err := nar.ValidateWithOptions(bytes.NewReader(data), nar.Options{
			AllowAbsoluteSymlinks: true,
		})
		if err != nil {
			t.Fatalf("option should allow absolute target: %v", err)
		}
		if report.SymlinkCount != 1 {
			t.Fatalf("symlink count=%d want 1", report.SymlinkCount)
		}
	})
}

func TestSymlinkCyclesRejected(t *testing.T) {
	t.Run("mutual cycle", func(t *testing.T) {
		data := archive(directoryNode(
			entry("a", symlinkNode("b")),
			entry("b", symlinkNode("a")),
		))
		v := requireCodeBytes(t, data, nar.CodeSymlinkCycle)
		if !strings.Contains(v.Detail, "a") || !strings.Contains(v.Detail, "b") {
			t.Fatalf("cycle detail should describe chain: %q", v.Detail)
		}
	})

	t.Run("self cycle", func(t *testing.T) {
		data := archive(directoryNode(entry("loop", symlinkNode("loop"))))
		requireCodeBytes(t, data, nar.CodeSymlinkCycle)
	})

	t.Run("three node chain cycle", func(t *testing.T) {
		data := archive(directoryNode(
			entry("c1", symlinkNode("c2")),
			entry("c2", symlinkNode("c3")),
			entry("c3", symlinkNode("c1")),
		))
		requireCodeBytes(t, data, nar.CodeSymlinkCycle)
	})

	t.Run("cycle across nested directories", func(t *testing.T) {
		data := archive(directoryNode(
			entry("d", directoryNode(
				entry("x", symlinkNode("../y")),
			)),
			entry("y", symlinkNode("d/x")),
		))
		requireCodeBytes(t, data, nar.CodeSymlinkCycle)
	})

	t.Run("chain ending at regular file is fine", func(t *testing.T) {
		data := archive(directoryNode(
			entry("l1", symlinkNode("l2")),
			entry("l2", symlinkNode("target")),
			entry("target", regularNode([]byte("data"), false)),
		))
		requireValid(t, data)
	})

	t.Run("chain ending at directory is fine", func(t *testing.T) {
		data := archive(directoryNode(
			entry("link", symlinkNode("real-dir")),
			entry("real-dir", directoryNode(entry("f", regularNode(nil, false)))),
		))
		requireValid(t, data)
	})
}

func TestOptionsLimits(t *testing.T) {
	data := fullTree()

	t.Run("max meta string cap", func(t *testing.T) {
		_, err := nar.ValidateWithOptions(bytes.NewReader(data), nar.Options{MaxMetaString: 8})
		requireCode(t, err, nar.CodeLimit)
	})

	t.Run("max archive bytes cap", func(t *testing.T) {
		_, err := nar.ValidateWithOptions(bytes.NewReader(data), nar.Options{MaxArchiveBytes: 64})
		requireCode(t, err, nar.CodeLimit)
	})

	t.Run("generous limits pass", func(t *testing.T) {
		report, err := nar.ValidateWithOptions(bytes.NewReader(data), nar.Options{
			MaxMetaString:   1 << 20,
			MaxArchiveBytes: 1 << 30,
		})
		if err != nil {
			t.Fatalf("expected pass with generous limits: %v", err)
		}
		if report.RegularCount != 4 {
			t.Fatalf("regular count=%d", report.RegularCount)
		}
	})
}

func TestErrorClassificationHelpers(t *testing.T) {
	_, err := nar.ValidateBytes([]byte("not a nar at all"))
	if nar.CodeOf(err) == "" {
		t.Fatal("CodeOf should return a code for validation errors")
	}
	var violation *nar.Violation
	if !errors.As(err, &violation) {
		t.Fatal("errors.As should find *Violation")
	}
	if nar.CodeOf(io.EOF) != "" {
		t.Fatal("CodeOf(non-violation) should be empty")
	}
	if _, ok := nar.AsViolation(io.EOF); ok {
		t.Fatal("AsViolation should not match io.EOF")
	}

	// Error string is informative and stable.
	data := archive(directoryNode(entry("bad/name", regularNode(nil, false))))
	_, err = nar.ValidateBytes(data)
	v := requireCode(t, err, nar.CodeName)
	if !strings.Contains(v.Error(), string(nar.CodeName)) || !strings.Contains(v.Error(), "bad/name") {
		t.Fatalf("error text should contain code and detail: %q", v.Error())
	}
}

func TestRepeatedValidationDeterministic(t *testing.T) {
	attacks := [][]byte{
		append(archive(directoryNode(entry("b", regularNode(nil, false)))),
			archive(directoryNode(entry("a", regularNode(nil, false))))...), // trailing garbage too
		archive(directoryNode(entry("a", symlinkNode("a")))),
		newWire().str("nix-archive-1").u64(mathMaxUint64).bytes(),
	}
	for i, data := range attacks {
		_, firstErr := nar.ValidateBytes(data)
		first := nar.CodeOf(firstErr)
		if first == "" {
			t.Fatalf("sample %d expected to be rejected", i)
		}
		for repeat := 0; repeat < 3; repeat++ {
			_, err := nar.ValidateBytes(data)
			if got := nar.CodeOf(err); got != first {
				t.Fatalf("sample %d: nondeterministic code %q vs %q", i, got, first)
			}
		}
	}
}
