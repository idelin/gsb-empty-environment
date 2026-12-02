package chm

import (
	"strings"
	"testing"
)

func TestValidatePathNameRules(t *testing.T) {
	cases := []struct {
		name       string
		path       string
		strict     bool
		wantCode   FindingCode
		wantNoCode FindingCode
	}{
		{"absolute html", "/index.html", true, "", CodePathTraversalSegment},
		{"nested clean", "/help/intro/page.html", true, "", CodePathTraversalSegment},
		{"traversal prefix", "/../evil.html", true, CodePathTraversalSegment, ""},
		{"traversal middle", "/a/../../b.html", true, CodePathTraversalSegment, ""},
		{"dot segment", "/./index.html", true, CodePathDotSegment, ""},
		{"dotdot alone", "..", true, CodePathTraversalSegment, ""},
		{"not absolute", "index.html", true, CodePathNotAbsolute, ""},
		{"backslash", `/dir\evil.html`, true, CodePathBackslash, ""},
		{"nul byte", "/a\x00b.html", true, CodePathNulByte, ""},
		{"bad utf8", "/\xff\xfe.html", true, CodePathInvalidUTF8, ""},
		{"system stream relaxed", "::DataSpace/Storage/MSCompressed/ControlData", false, "", CodePathTraversalSegment},
		{"long path", "/" + strings.Repeat("a", 5000), true, CodePathTooLong, ""},
	}
	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			maxLen := 4096
			if tc.name == "long path" {
				maxLen = 128
			}
			issues := validatePathName(tc.path, maxLen, tc.strict)
			codes := map[FindingCode]bool{}
			for _, iss := range issues {
				codes[iss.code] = true
			}
			if tc.wantCode != "" && !codes[tc.wantCode] {
				t.Fatalf("path %q: expected issue %s, got %v", tc.path, tc.wantCode, codes)
			}
			if tc.wantNoCode != "" && codes[tc.wantNoCode] {
				t.Fatalf("path %q: unexpected issue %s, got %v", tc.path, tc.wantNoCode, codes)
			}
		})
	}
}

func TestRiskyExtensionMarking(t *testing.T) {
	for _, name := range []string{"/x/evil.exe", "/scripts/payload.js", "/macro.vbs", "/tool.ps1", "/run.bat"} {
		if _, ok := riskyExtension(name); !ok {
			t.Errorf("expected risky extension for %s", name)
		}
	}
	for _, name := range []string{"/index.html", "/style.css", "/logo.png", "/data.bin"} {
		if _, ok := riskyExtension(name); ok {
			t.Errorf("unexpected risky extension for %s", name)
		}
	}
}

func TestFoldLower(t *testing.T) {
	if foldLower("/Index.HTML") != foldLower("/index.html") {
		t.Fatal("case folding mismatch")
	}
}
