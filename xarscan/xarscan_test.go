package xarscan_test

import (
	"bytes"
	"encoding/json"
	"errors"
	"math"
	"os"
	"path/filepath"
	"strings"
	"testing"

	"formal.local/w08-a277a6c99e/xarscan"
)

func entryByPath(rep *xarscan.Report, path string) *xarscan.Entry {
	for i := range rep.Entries {
		if rep.Entries[i].Path == path {
			return &rep.Entries[i]
		}
	}
	return nil
}

func requireAnyCode(t *testing.T, rep *xarscan.Report, codes ...string) {
	t.Helper()
	for _, code := range codes {
		if rep.HasCode(code) {
			return
		}
	}
	t.Fatalf("expected one of %v but report had:\n%s", codes, dumpFindings(rep))
}

// validRichArchive builds a clean archive with nested files and a safe
// relative symlink.
func validRichArchive(t *testing.T, alg uint32, style string) []byte {
	t.Helper()
	cfg := defaultTBConfig()
	cfg.HeaderAlg = alg
	cfg.TOCAlgStyle = style
	b := newBuilder(t, cfg)
	hello := b.file("hello.txt", []byte("hello world\n"))
	nested := b.file("nested.txt", []byte("nested contents\n"))
	dir := b.dir("dir", nested)
	relink := b.symlink("relink", "hello.txt")
	root := b.dir("root", hello, dir, relink)
	b.add(root)
	return b.Build()
}

func TestNormalArchiveAcrossAlgorithms(t *testing.T) {
	cases := []struct {
		name      string
		alg       uint32
		style     string
		digestLen int
	}{
		{"sha1", xarscan.AlgSHA1, "sha1", 20},
		{"md5", xarscan.AlgMD5, "md5", 16},
		{"sha256", xarscan.AlgSHA256, "sha256", 32},
		{"sha512", xarscan.AlgSHA512, "sha512", 64},
	}
	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			arc := validRichArchive(t, tc.alg, tc.style)
			rep := scanMust(t, arc, xarscan.DefaultOptions())
			requireSafe(t, rep)
			if rep.EntryCount != 5 {
				t.Fatalf("EntryCount = %d, want 5", rep.EntryCount)
			}
			if rep.Header.ChecksumAlg != tc.alg {
				t.Fatalf("header alg = %d, want %d", rep.Header.ChecksumAlg, tc.alg)
			}
			if want := int64(heapStartOf(arc)); rep.HeapStart != want {
				t.Fatalf("HeapStart = %d, want %d", rep.HeapStart, want)
			}
			hello := entryByPath(rep, "root/hello.txt")
			if hello == nil || hello.Data == nil {
				t.Fatal("missing root/hello.txt data entry")
			}
			if !hello.Data.InBounds {
				t.Fatal("hello.txt segment reported out of bounds")
			}
			if hello.Data.ChecksumAlg != tc.style {
				t.Fatalf("checksum alg = %q, want %q", hello.Data.ChecksumAlg, tc.style)
			}
			wantCksum := testDigestHex(tc.style, []byte("hello world\n"))
			if hello.Data.Checksum != wantCksum {
				t.Fatalf("declared checksum = %s, want %s", hello.Data.Checksum, wantCksum)
			}
			if len(hello.Data.Checksum) != tc.digestLen*2 {
				t.Fatalf("checksum hex length = %d, want %d", len(hello.Data.Checksum), tc.digestLen*2)
			}
			if link := entryByPath(rep, "root/relink"); link == nil || link.LinkTarget != "hello.txt" {
				t.Fatalf("relink entry missing or wrong target: %+v", link)
			}
			if rep.CriticalCount() != 0 {
				t.Fatalf("clean archive produced critical findings:\n%s", dumpFindings(rep))
			}
		})
	}
}

func TestScanReaderAtAndFile(t *testing.T) {
	arc := validRichArchive(t, xarscan.AlgSHA1, "sha1")
	// The zero Options value must be usable: numeric limits fall back to
	// defaults and verification stays enabled.
	zeroRep := scanMust(t, arc, xarscan.Options{})
	requireSafe(t, zeroRep)

	rep, err := xarscan.Scan(bytes.NewReader(arc), int64(len(arc)), xarscan.DefaultOptions())
	if err != nil {
		t.Fatalf("Scan ReaderAt: %v", err)
	}
	requireSafe(t, rep)

	path := filepath.Join(t.TempDir(), "sample.xar")
	if err := os.WriteFile(path, arc, 0o644); err != nil {
		t.Fatalf("write sample: %v", err)
	}
	fileRep, err := xarscan.ScanFile(path, xarscan.DefaultOptions())
	if err != nil {
		t.Fatalf("ScanFile: %v", err)
	}
	requireSafe(t, fileRep)

	if _, err := xarscan.ScanFile(filepath.Join(t.TempDir(), "does-not-exist.xar"), xarscan.DefaultOptions()); err == nil {
		t.Fatal("ScanFile on missing path should return an error")
	}

	if _, err := xarscan.Scan(nil, 10, xarscan.DefaultOptions()); err == nil {
		t.Fatal("Scan with nil ReaderAt should error")
	}
	if _, err := xarscan.Scan(bytes.NewReader(arc), -1, xarscan.DefaultOptions()); err == nil {
		t.Fatal("Scan with negative size should error")
	}

	checkRep, err := xarscan.Check(arc)
	if err != nil {
		t.Fatalf("Check: %v", err)
	}
	requireSafe(t, checkRep)
}

func TestParseHeaderPublicAPI(t *testing.T) {
	arc := validRichArchive(t, xarscan.AlgSHA256, "sha256")
	h, err := xarscan.ParseHeader(arc[:xarscan.HeaderSize])
	if err != nil {
		t.Fatalf("ParseHeader: %v", err)
	}
	if h.Magic != xarscan.HeaderMagic || h.HeaderLength != 28 || h.Version != 1 {
		t.Fatalf("unexpected header: %+v", h)
	}
	if h.ChecksumAlg != xarscan.AlgSHA256 {
		t.Fatalf("alg = %d", h.ChecksumAlg)
	}
	if _, err := xarscan.ParseHeader(arc[:10]); !errors.Is(err, xarscan.ErrHeaderTooShort) {
		t.Fatalf("short header error = %v, want ErrHeaderTooShort", err)
	}
	bad := append([]byte{}, arc...)
	copy(bad[0:4], "XXXX")
	if _, err := xarscan.ParseHeader(bad[:xarscan.HeaderSize]); !errors.Is(err, xarscan.ErrBadMagic) {
		t.Fatalf("bad magic error = %v, want ErrBadMagic", err)
	}
}

func TestHeaderAttacks(t *testing.T) {
	t.Run("bad magic", func(t *testing.T) {
		arc := validRichArchive(t, xarscan.AlgSHA1, "sha1")
		copy(arc[0:4], "XXXX")
		rep := scanMust(t, arc, xarscan.DefaultOptions())
		requireCode(t, rep, xarscan.CodeBadMagic)
		requireUnsafe(t, rep)
	})

	t.Run("truncated header", func(t *testing.T) {
		arc := validRichArchive(t, xarscan.AlgSHA1, "sha1")
		rep := scanMust(t, arc[:12], xarscan.DefaultOptions())
		requireCode(t, rep, xarscan.CodeTruncatedHeader)
		requireUnsafe(t, rep)
	})

	t.Run("unsupported version", func(t *testing.T) {
		cfg := defaultTBConfig()
		cfg.Version = 2
		b := newBuilder(t, cfg)
		b.add(b.file("a.txt", []byte("a")))
		rep := scanMust(t, b.Build(), xarscan.DefaultOptions())
		requireCode(t, rep, xarscan.CodeUnsupportedVersion)
		requireUnsafe(t, rep)
	})

	t.Run("header length zero falls back to fixed header", func(t *testing.T) {
		arc := validRichArchive(t, xarscan.AlgSHA1, "sha1")
		arc[5] = 0 // big-endian uint16 header length at bytes 4..5 becomes 0
		rep := scanMust(t, arc, xarscan.DefaultOptions())
		requireCode(t, rep, xarscan.CodeBadHeaderLength)
		requireNoCode(t, rep, xarscan.CodeTOCChecksumMismatch)
		if entryByPath(rep, "root/hello.txt") == nil {
			t.Fatal("expected traversal to continue after header-length fallback")
		}
	})

	t.Run("header length beyond archive", func(t *testing.T) {
		cfg := defaultTBConfig()
		cfg.HeaderLength = 60000
		b := newBuilder(t, cfg)
		b.add(b.file("a.txt", []byte("a")))
		rep := scanMust(t, b.Build(), xarscan.DefaultOptions())
		requireCode(t, rep, xarscan.CodeBadHeaderLength)
		requireCode(t, rep, xarscan.CodeRangeOutOfBounds)
		requireUnsafe(t, rep)
	})
}

func TestTOCDecompressionBomb(t *testing.T) {
	t.Run("byte cap blocks oversized TOC", func(t *testing.T) {
		toc := repetitiveTOC(200000)
		arc := assembleArchive(t, xarscan.AlgSHA1, 28, 1, toc, nil, nil, nil)
		opts := xarscan.DefaultOptions()
		opts.MaxTOCUncompressedBytes = 1 << 20 // 1 MiB
		opts.MaxCompressionRatio = 1_000_000
		rep := scanMust(t, arc, opts)
		requireCode(t, rep, xarscan.CodeTOCBomb)
		requireUnsafe(t, rep)
	})

	t.Run("ratio cap blocks high expansion", func(t *testing.T) {
		toc := repetitiveTOC(20000)
		arc := assembleArchive(t, xarscan.AlgSHA1, 28, 1, toc, nil, nil, nil)
		opts := xarscan.DefaultOptions()
		opts.MaxTOCUncompressedBytes = 64 << 20
		opts.MaxCompressionRatio = 10
		rep := scanMust(t, arc, opts)
		requireCode(t, rep, xarscan.CodeTOCRatioExceeded)
		requireUnsafe(t, rep)
	})

	t.Run("corrupt zlib stream reported", func(t *testing.T) {
		arc := validRichArchive(t, xarscan.AlgSHA1, "sha1")
		// Flip a byte inside the zlib TOC stream.
		arc[28+3] ^= 0xFF
		rep := scanMust(t, arc, xarscan.DefaultOptions())
		requireAnyCode(t, rep,
			xarscan.CodeTOCDecompressFailed,
			xarscan.CodeTOCChecksumMismatch,
			xarscan.CodeTOCParseFailed)
		requireUnsafe(t, rep)
	})
}

func TestTOCChecksumVerification(t *testing.T) {
	t.Run("stored digest tampered", func(t *testing.T) {
		cfg := defaultTBConfig()
		cfg.BadTOCDigest = true
		b := newBuilder(t, cfg)
		b.add(b.file("a.txt", []byte("a")))
		rep := scanMust(t, b.Build(), xarscan.DefaultOptions())
		requireCode(t, rep, xarscan.CodeTOCChecksumMismatch)
		requireUnsafe(t, rep)
	})

	t.Run("inline wrong hex", func(t *testing.T) {
		cfg := defaultTBConfig()
		cfg.TOCChecksumMode = "inline"
		cfg.TOCInlineHex = strings.Repeat("ab", 20)
		b := newBuilder(t, cfg)
		b.add(b.file("a.txt", []byte("a")))
		rep := scanMust(t, b.Build(), xarscan.DefaultOptions())
		requireCode(t, rep, xarscan.CodeTOCChecksumMismatch)
	})

	t.Run("inline malformed hex", func(t *testing.T) {
		cfg := defaultTBConfig()
		cfg.TOCChecksumMode = "inline"
		cfg.TOCInlineHex = "zzzz"
		b := newBuilder(t, cfg)
		b.add(b.file("a.txt", []byte("a")))
		rep := scanMust(t, b.Build(), xarscan.DefaultOptions())
		requireCode(t, rep, xarscan.CodeTOCChecksumMalformed)
	})

	t.Run("missing TOC checksum", func(t *testing.T) {
		cfg := defaultTBConfig()
		cfg.TOCChecksumMode = "omit"
		b := newBuilder(t, cfg)
		b.add(b.file("a.txt", []byte("a")))
		rep := scanMust(t, b.Build(), xarscan.DefaultOptions())
		requireCode(t, rep, xarscan.CodeTOCChecksumMissing)
		requireUnsafe(t, rep)
	})

	t.Run("disabled TOC verification passes clean archive", func(t *testing.T) {
		arc := validRichArchive(t, xarscan.AlgSHA1, "sha1")
		opts := xarscan.DefaultOptions()
		opts.DisableTOCChecksum = true
		rep := scanMust(t, arc, opts)
		requireSafe(t, rep)
	})
}

func TestHeapRangeAndOverflow(t *testing.T) {
	t.Run("offset beyond archive", func(t *testing.T) {
		b := newBuilder(t)
		b.add(b.file("ok.txt", []byte("ok")))
		evil := &tbNode{
			Name: "evil.bin", Type: "file", Content: []byte("x"),
			ForceOffset: ptrU64(10_000_000), ForceLength: ptrU64(16), ForceSize: ptrU64(16),
			DeclChecksum: "omit",
		}
		b.add(evil)
		rep := scanMust(t, b.Build(), xarscan.DefaultOptions())
		requireCode(t, rep, xarscan.CodeRangeOutOfBounds)
		requireUnsafe(t, rep)
	})

	t.Run("uint64 overflow on heap start add", func(t *testing.T) {
		b := newBuilder(t)
		evil := &tbNode{
			Name: "overflow.bin", Type: "file",
			ForceOffset: ptrU64(math.MaxUint64 - 5), ForceLength: ptrU64(100), ForceSize: ptrU64(100),
			DeclChecksum: "omit",
		}
		b.add(evil)
		rep := scanMust(t, b.Build(), xarscan.DefaultOptions())
		requireCode(t, rep, xarscan.CodeRangeOverflow)
		requireUnsafe(t, rep)
	})

	t.Run("offset and length both max", func(t *testing.T) {
		b := newBuilder(t)
		evil := &tbNode{
			Name: "max.bin", Type: "file",
			ForceOffset: ptrU64(math.MaxUint64), ForceLength: ptrU64(math.MaxUint64), ForceSize: ptrU64(math.MaxUint64),
			DeclChecksum: "omit",
		}
		b.add(evil)
		rep := scanMust(t, b.Build(), xarscan.DefaultOptions())
		requireCode(t, rep, xarscan.CodeRangeOverflow)
	})

	t.Run("negative-looking numeric rejected", func(t *testing.T) {
		toc := []byte(`<?xml version="1.0"?><xar><toc><checksum style="sha1"><size>20</size><offset>0</offset></checksum>
<file id="1"><name>neg.txt</name><type>file</type><data><offset>-1</offset><length>5</length><size>5</size></data></file>
</toc></xar>`)
		arc := assembleArchive(t, xarscan.AlgSHA1, 28, 1, toc, bytes.Repeat([]byte{0}, 32), nil, nil)
		rep := scanMust(t, arc, xarscan.DefaultOptions())
		requireCode(t, rep, xarscan.CodeNumericInvalid)
	})
}

func TestHeapAliasSmuggling(t *testing.T) {
	b := newBuilder(t)
	shared := []byte("shared-heap-bytes-12345")
	benign := b.file("benign.txt", shared)
	b.add(benign)
	alias := &tbNode{
		Name: "alias.txt", Type: "file", Content: shared,
		ForceOffset: ptrU64(20), ForceLength: ptrU64(uint64(len(shared))), ForceSize: ptrU64(uint64(len(shared))),
	}
	b.add(alias)
	arc := b.Build()
	// The canonical sha1 TOC digest reserves heap offset 0..19, so the first
	// data segment is allocated at offset 20.
	if benign.assignedOff != 20 {
		t.Fatalf("first data offset = %d, want 20", benign.assignedOff)
	}
	rep := scanMust(t, arc, xarscan.DefaultOptions())
	requireCode(t, rep, xarscan.CodeHeapAlias)
	requireNoCode(t, rep, xarscan.CodeChecksumMismatch)
	requireUnsafe(t, rep)
}

func TestHeapOverlap(t *testing.T) {
	b := newBuilder(t)
	b.add(b.file("big.bin", bytes.Repeat([]byte("Z"), 200)))
	a := &tbNode{Name: "a.dat", Type: "file", DeclChecksum: "omit",
		ForceOffset: ptrU64(40), ForceLength: ptrU64(60), ForceSize: ptrU64(60)}
	c := &tbNode{Name: "c.dat", Type: "file", DeclChecksum: "omit",
		ForceOffset: ptrU64(70), ForceLength: ptrU64(60), ForceSize: ptrU64(60)}
	b.add(a)
	b.add(c)
	rep := scanMust(t, b.Build(), xarscan.DefaultOptions())
	requireCode(t, rep, xarscan.CodeHeapOverlap)
	requireUnsafe(t, rep)
}

func TestPathTraversalAttacks(t *testing.T) {
	cases := []struct {
		name string
		node func(b *tbBuilder) *tbNode
		code string
	}{
		{
			name: "dotdot in top-level name",
			node: func(b *tbBuilder) *tbNode {
				return &tbNode{Name: "../escape.txt", Type: "file", Content: []byte("x")}
			},
			code: xarscan.CodePathTraversal,
		},
		{
			name: "absolute posix name",
			node: func(b *tbBuilder) *tbNode {
				return &tbNode{Name: "/etc/passwd", Type: "file", Content: []byte("x")}
			},
			code: xarscan.CodePathAbsolute,
		},
		{
			name: "deep dotdot under directory",
			node: func(b *tbBuilder) *tbNode {
				child := &tbNode{Name: "../../../../tmp/evil", Type: "file", Content: []byte("x")}
				return b.dir("pkg", child)
			},
			code: xarscan.CodePathTraversal,
		},
		{
			name: "backslash traversal",
			node: func(b *tbBuilder) *tbNode {
				return &tbNode{Name: `..\..\windows\evil`, Type: "file", Content: []byte("x")}
			},
			code: xarscan.CodePathTraversal,
		},
		{
			name: "windows drive absolute",
			node: func(b *tbBuilder) *tbNode {
				return &tbNode{Name: `C:\Windows\System32\evil`, Type: "file", Content: []byte("x")}
			},
			code: xarscan.CodePathAbsolute,
		},
	}
	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			b := newBuilder(t)
			b.add(tc.node(b))
			rep := scanMust(t, b.Build(), xarscan.DefaultOptions())
			requireCode(t, rep, tc.code)
			requireUnsafe(t, rep)
		})
	}
}

func TestSymlinkEscape(t *testing.T) {
	cases := []struct {
		name   string
		target string
		under  string // parent directory name; "" means top level
		escape bool
	}{
		{"relative dotdot out", "../../../../etc/passwd", "root", true},
		{"absolute posix", "/etc/hosts", "", true},
		{"backslash dotdot", `..\..\..\etc\passwd`, "root", true},
		{"safe sibling", "hello.txt", "root", false},
		{"safe internal dotdot", "sub/../hello.txt", "root", false},
	}
	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			b := newBuilder(t)
			hello := b.file("hello.txt", []byte("hi"))
			link := b.symlink("evil-link", tc.target)
			if tc.under == "" {
				b.add(hello)
				b.add(link)
			} else {
				root := b.dir(tc.under, hello, link)
				b.add(root)
			}
			rep := scanMust(t, b.Build(), xarscan.DefaultOptions())
			if tc.escape {
				f := requireCode(t, rep, xarscan.CodeSymlinkEscape)
				if !strings.Contains(f.Message, "etc") {
					t.Fatalf("finding message %q does not reference the escaped target", f.Message)
				}
				requireUnsafe(t, rep)
			} else {
				requireNoCode(t, rep, xarscan.CodeSymlinkEscape)
				requireSafe(t, rep)
			}
		})
	}
}

func TestDuplicatePathEntries(t *testing.T) {
	b := newBuilder(t)
	b.add(b.file("dup.txt", []byte("first")))
	b.add(b.file("dup.txt", []byte("second")))
	rep := scanMust(t, b.Build(), xarscan.DefaultOptions())
	f := requireCode(t, rep, xarscan.CodeDuplicatePath)
	if !strings.Contains(f.Message, "dup.txt") {
		t.Fatalf("duplicate finding should name path: %+v", f)
	}
	requireUnsafe(t, rep)
}

func TestContentTamperDetection(t *testing.T) {
	b := newBuilder(t)
	secret := []byte("tamper-me-please")
	f := b.file("secret.txt", secret)
	b.add(f)
	arc := b.Build()
	requireSafe(t, scanMust(t, arc, xarscan.DefaultOptions()))

	absTarget := int(heapStartOf(arc)) + int(f.assignedOff) + 1
	arc[absTarget] ^= 0xFF
	rep := scanMust(t, arc, xarscan.DefaultOptions())
	requireCode(t, rep, xarscan.CodeChecksumMismatch)
	requireUnsafe(t, rep)

	// With content hashing disabled the same heap mutation is not flagged.
	opts := xarscan.DefaultOptions()
	opts.DisableContentHashes = true
	muted := scanMust(t, arc, opts)
	requireNoCode(t, muted, xarscan.CodeChecksumMismatch)
	requireSafe(t, muted)
}

func TestDeclaredChecksumErrors(t *testing.T) {
	t.Run("wrong declared digest", func(t *testing.T) {
		b := newBuilder(t)
		b.add(&tbNode{Name: "lied.txt", Type: "file", Content: []byte("abc"), DeclChecksum: strings.Repeat("0", 40)})
		rep := scanMust(t, b.Build(), xarscan.DefaultOptions())
		requireCode(t, rep, xarscan.CodeChecksumMismatch)
	})

	t.Run("malformed hex", func(t *testing.T) {
		b := newBuilder(t)
		b.add(&tbNode{Name: "bad.txt", Type: "file", Content: []byte("abc"), DeclChecksum: "not-hex"})
		rep := scanMust(t, b.Build(), xarscan.DefaultOptions())
		requireCode(t, rep, xarscan.CodeChecksumMalformed)
	})

	t.Run("wrong digest length", func(t *testing.T) {
		b := newBuilder(t)
		b.add(&tbNode{Name: "short.txt", Type: "file", Content: []byte("abc"), DeclChecksum: "abcd"})
		rep := scanMust(t, b.Build(), xarscan.DefaultOptions())
		requireCode(t, rep, xarscan.CodeChecksumMalformed)
	})
}

func TestMaxEntriesLimit(t *testing.T) {
	b := newBuilder(t)
	for i := 0; i < 50; i++ {
		b.add(b.file(strings.Repeat("f", 2)+string(rune('a'+i%26))+".txt", []byte("x")))
	}
	opts := xarscan.DefaultOptions()
	opts.MaxEntries = 10
	rep := scanMust(t, b.Build(), opts)
	requireCode(t, rep, xarscan.CodeTooManyEntries)
	if rep.EntryCount != 10 {
		t.Fatalf("EntryCount = %d, want 10", rep.EntryCount)
	}
}

func TestReportJSONShape(t *testing.T) {
	b := newBuilder(t)
	b.add(b.file("dup.txt", []byte("one")))
	b.add(b.file("dup.txt", []byte("two")))
	rep := scanMust(t, b.Build(), xarscan.DefaultOptions())
	raw, err := json.Marshal(rep)
	if err != nil {
		t.Fatalf("marshal report: %v", err)
	}
	s := string(raw)
	if !strings.Contains(s, xarscan.CodeDuplicatePath) || !strings.Contains(s, `"safe":false`) {
		t.Fatalf("JSON report missing code/safe flag: %s", s)
	}
	if len(rep.FindingsByCode(xarscan.CodeDuplicatePath)) != 1 {
		t.Fatal("FindingsByCode returned unexpected count")
	}
}
