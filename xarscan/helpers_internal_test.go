package xarscan

import (
	"math"
	"testing"
)

func TestCheckedAdd(t *testing.T) {
	if v, ok := checkedAdd(10, 20); !ok || v != 30 {
		t.Fatalf("checkedAdd(10,20) = %d,%v", v, ok)
	}
	if _, ok := checkedAdd(math.MaxUint64, 1); ok {
		t.Fatal("MaxUint64+1 must overflow")
	}
	if _, ok := checkedAdd(math.MaxUint64-5, 10); ok {
		t.Fatal("near-max addition must overflow")
	}
	if v, ok := checkedAdd(0, math.MaxUint64); !ok || v != math.MaxUint64 {
		t.Fatalf("0+MaxUint64 = %d,%v", v, ok)
	}
}

func TestResolveLinkTarget(t *testing.T) {
	cases := []struct {
		parent   string
		target   string
		cleaned  string
		escapes  bool
		absolute bool
	}{
		{"root", "hello.txt", "root/hello.txt", false, false},
		{"root", "./hello.txt", "root/hello.txt", false, false},
		{"root", "sub/../hello.txt", "root/hello.txt", false, false},
		{"root", "/etc/hosts", "/etc/hosts", true, true},
		{"root", "../../../../etc/passwd", "../../../etc/passwd", true, false},
		{"", "../outside", "../outside", true, false},
		{"root", `..\..\etc\passwd`, "../etc/passwd", true, false},
		{"root/sub", "../sibling", "root/sibling", false, false},
	}
	for _, tc := range cases {
		cleaned, escapes, absolute := resolveLinkTarget(tc.parent, tc.target)
		if cleaned != tc.cleaned || escapes != tc.escapes || absolute != tc.absolute {
			t.Errorf("resolveLinkTarget(%q,%q) = (%q,%v,%v), want (%q,%v,%v)",
				tc.parent, tc.target, cleaned, escapes, absolute, tc.cleaned, tc.escapes, tc.absolute)
		}
	}
}

func TestInspectName(t *testing.T) {
	if nul, abs, trav := inspectName("plain.txt"); nul || abs || trav {
		t.Fatalf("plain name flagged: %v %v %v", nul, abs, trav)
	}
	if _, abs, _ := inspectName("/etc/passwd"); !abs {
		t.Fatal("absolute POSIX name not detected")
	}
	if _, _, trav := inspectName("../x"); !trav {
		t.Fatal("../ traversal not detected")
	}
	if _, _, trav := inspectName(`a\..\b`); !trav {
		t.Fatal("backslash traversal not detected")
	}
	if _, abs, _ := inspectName(`C:\Windows\win.ini`); !abs {
		t.Fatal("Windows drive absolute name not detected")
	}
	if nul, _, _ := inspectName("bad\x00name"); !nul {
		t.Fatal("NUL name not detected")
	}
}

func TestResolveAlg(t *testing.T) {
	if alg, ok := resolveAlg("sha256", AlgSHA1); !ok || alg.size != 32 || alg.style != "sha256" {
		t.Fatalf("style override failed: %+v %v", alg, ok)
	}
	if alg, ok := resolveAlg("", AlgSHA512); !ok || alg.size != 64 {
		t.Fatalf("header fallback sha512 failed: %+v %v", alg, ok)
	}
	if alg, ok := resolveAlg("SHA-1", AlgNone); !ok || alg.size != 20 {
		t.Fatalf("case/alias style failed: %+v %v", alg, ok)
	}
	if _, ok := resolveAlg("bogus", AlgNone); ok {
		t.Fatal("unknown algorithm must not resolve")
	}
}

func TestOptionsNormalize(t *testing.T) {
	zero := Options{}.withDefaults()
	if zero.MaxEntries != DefaultMaxEntries || zero.MaxFindings != DefaultMaxFindings {
		t.Fatalf("zero options not defaulted: %+v", zero)
	}
	if zero.MaxTOCUncompressedBytes != DefaultMaxTOCUncompressedBytes ||
		zero.MaxTOCCompressedBytes != DefaultMaxTOCCompressedBytes ||
		zero.MaxCompressionRatio != DefaultMaxCompressionRatio {
		t.Fatalf("limit defaults wrong: %+v", zero)
	}
	custom := Options{MaxEntries: 3, MaxCompressionRatio: 4.2}.withDefaults()
	if custom.MaxEntries != 3 || custom.MaxCompressionRatio != 4.2 {
		t.Fatalf("explicit limits overwritten: %+v", custom)
	}
	if bad := (Options{MaxCompressionRatio: -1}).withDefaults(); bad.MaxCompressionRatio != DefaultMaxCompressionRatio {
		t.Fatal("negative ratio should default")
	}
}
