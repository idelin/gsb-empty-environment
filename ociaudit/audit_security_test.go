package ociaudit

import (
	"archive/tar"
	"strings"
	"testing"
)

func TestCrossLayerSymlinkSwapBlocked(t *testing.T) {
	f := newFixture(t)
	f.configUser = "appuser"
	// 层 0：攻击者把 app/cfg 换成指向宿主 /etc 的绝对符号链接。
	f.addLayer(t, []tarEntry{
		dirEntry("app/"),
		symlinkEntry("app/cfg", "/etc"),
	})
	// 层 1：尝试经符号链接向宿主机 /etc/passwd 写入。
	f.addLayer(t, []tarEntry{
		regEntry("app/cfg/passwd", 0o644, []byte("pwned")),
	})
	f.write(t, nil)

	_, err := Audit(f.root)
	v := expectViolation(t, err, ViolationSymlinkEscape)
	if !strings.Contains(v.Detail, "/etc") {
		t.Fatalf("expected detail to mention absolute target /etc, got %q", v.Detail)
	}
}

func TestCrossLayerRelativeSymlinkSwapBlocked(t *testing.T) {
	f := newFixture(t)
	f.configUser = "appuser"
	f.addLayer(t, []tarEntry{
		dirEntry("app/"),
		symlinkEntry("app/cfg", "../../etc"),
	})
	f.addLayer(t, []tarEntry{
		regEntry("app/cfg/passwd", 0o644, []byte("pwned")),
	})
	f.write(t, nil)

	_, err := Audit(f.root)
	expectViolation(t, err, ViolationSymlinkEscape)
}

func TestSymlinkSwapHardlinkBlocked(t *testing.T) {
	f := newFixture(t)
	f.configUser = "appuser"
	f.addLayer(t, []tarEntry{
		dirEntry("app/"),
		regEntry("app/real.txt", 0o644, []byte("data")),
		symlinkEntry("app/link", "/etc"),
	})
	// 经越界符号链接路径创建硬链接，必须阻断。
	f.addLayer(t, []tarEntry{
		hardlinkEntry("app/link/passwd", "app/real.txt"),
	})
	f.write(t, nil)

	_, err := Audit(f.root)
	// 硬链接创建路径上的越界符号链接以 hardlink 违例类别包装返回，
	// 根因仍必须是 symlink_escape。
	v := expectViolation(t, err, ViolationHardlinkTarget)
	if !strings.Contains(v.Detail, string(ViolationSymlinkEscape)) {
		t.Fatalf("expected hardlink failure to wrap symlink escape, got %q", v.Detail)
	}
}

func TestHardlinkMissingTargetRejected(t *testing.T) {
	f := newFixture(t)
	f.configUser = "appuser"
	f.addLayer(t, []tarEntry{
		dirEntry("app/"),
		hardlinkEntry("app/hl", "app/missing"),
	})
	f.write(t, nil)

	_, err := Audit(f.root)
	expectViolation(t, err, ViolationHardlinkTarget)
}

func TestAbsoluteTarPathRejected(t *testing.T) {
	f := newFixture(t)
	f.configUser = "appuser"
	f.addLayer(t, []tarEntry{
		regEntry("/etc/passwd", 0o644, []byte("x")),
	})
	f.write(t, nil)

	_, err := Audit(f.root)
	expectViolation(t, err, ViolationUnsafePath)
}

func TestParentTraversalTarPathRejected(t *testing.T) {
	f := newFixture(t)
	f.configUser = "appuser"
	f.addLayer(t, []tarEntry{
		regEntry("app/../../escape.txt", 0o644, []byte("x")),
	})
	f.write(t, nil)

	_, err := Audit(f.root)
	expectViolation(t, err, ViolationUnsafePath)
}

func TestMalformedWhiteoutDotDotRejected(t *testing.T) {
	f := newFixture(t)
	f.configUser = "appuser"
	f.addLayer(t, []tarEntry{
		dirEntry("app/"),
		regEntry("app/x", 0o644, []byte("x")),
	})
	f.addLayer(t, []tarEntry{
		whiteoutEntry("app/.wh...", tar.TypeReg, 0, ""), // 删除目标名为 ".."
	})
	f.write(t, nil)

	_, err := Audit(f.root)
	expectViolation(t, err, ViolationMalformedWhiteout)
}

func TestMalformedWhiteoutEmptyTargetRejected(t *testing.T) {
	f := newFixture(t)
	f.configUser = "appuser"
	f.addLayer(t, []tarEntry{
		dirEntry("app/"),
	})
	f.addLayer(t, []tarEntry{
		whiteoutEntry("app/.wh.", tar.TypeReg, 0, ""),
	})
	f.write(t, nil)

	_, err := Audit(f.root)
	expectViolation(t, err, ViolationMalformedWhiteout)
}

func TestSymlinkDisguisedWhiteoutRejected(t *testing.T) {
	f := newFixture(t)
	f.configUser = "appuser"
	f.addLayer(t, []tarEntry{
		dirEntry("app/"),
		regEntry("app/secret", 0o644, []byte("s")),
	})
	f.addLayer(t, []tarEntry{
		whiteoutEntry("app/.wh.secret", tar.TypeSymlink, 0, "/etc"),
	})
	f.write(t, nil)

	_, err := Audit(f.root)
	expectViolation(t, err, ViolationMalformedWhiteout)
}

func TestNonZeroSizeWhiteoutRejected(t *testing.T) {
	f := newFixture(t)
	f.configUser = "appuser"
	f.addLayer(t, []tarEntry{
		dirEntry("app/"),
	})
	f.addLayer(t, []tarEntry{
		whiteoutEntry("app/.wh.payload", tar.TypeReg, 5, ""),
	})
	f.write(t, nil)

	_, err := Audit(f.root)
	expectViolation(t, err, ViolationMalformedWhiteout)
}

func TestWhiteoutMissingParentRejected(t *testing.T) {
	f := newFixture(t)
	f.configUser = "appuser"
	f.addLayer(t, []tarEntry{
		dirEntry("app/"),
	})
	f.addLayer(t, []tarEntry{
		whiteoutEntry("app/ghost/.wh.file", tar.TypeReg, 0, ""),
	})
	f.write(t, nil)

	_, err := Audit(f.root)
	expectViolation(t, err, ViolationMalformedWhiteout)
}

func TestNestedWhiteoutComponentRejected(t *testing.T) {
	f := newFixture(t)
	f.configUser = "appuser"
	f.addLayer(t, []tarEntry{
		dirEntry("app/"),
		regEntry("app/data", 0o644, []byte("d")),
	})
	// whiteout 标记出现在路径中间，而非最终组件。
	f.addLayer(t, []tarEntry{
		regEntry("app/.wh.data/child", 0o644, []byte("x")),
	})
	f.write(t, nil)

	_, err := Audit(f.root)
	expectViolation(t, err, ViolationMalformedWhiteout)
}

func TestWhiteoutThroughEscapingSymlinkRejected(t *testing.T) {
	f := newFixture(t)
	f.configUser = "appuser"
	f.addLayer(t, []tarEntry{
		dirEntry("app/"),
		symlinkEntry("app/evil", "../../etc"),
	})
	// 试图借越界符号链接向根外投放删除标记。
	f.addLayer(t, []tarEntry{
		whiteoutEntry("app/evil/.wh.passwd", tar.TypeReg, 0, ""),
	})
	f.write(t, nil)

	_, err := Audit(f.root)
	expectViolation(t, err, ViolationMalformedWhiteout)
}

func TestHardlinkThroughRelativeSymlinkEscapeRejected(t *testing.T) {
	f := newFixture(t)
	f.configUser = "appuser"
	f.addLayer(t, []tarEntry{
		dirEntry("app/"),
		symlinkEntry("app/out", "../../etc"),
	})
	f.addLayer(t, []tarEntry{
		hardlinkEntry("app/clobber", "app/out/passwd"),
	})
	f.write(t, nil)

	_, err := Audit(f.root)
	expectViolation(t, err, ViolationHardlinkTarget)
}

func TestOpaqueWhiteoutMergeSemantics(t *testing.T) {
	f := newFixture(t)
	f.configUser = "appuser"
	f.addLayer(t, []tarEntry{
		dirEntry("etc/"),
		regEntry("etc/keep-base", 0o644, []byte("base")),
		regEntry("etc/drop-old", 0o644, []byte("old")),
		regEntry("top.txt", 0o644, []byte("top")),
	})
	f.addLayer(t, []tarEntry{
		whiteoutEntry("etc/.wh..wh..opq", tar.TypeReg, 0, ""),
		regEntry("etc/fresh", 0o644, []byte("fresh")),
	})
	f.write(t, nil)

	report, err := Audit(f.root)
	if err != nil {
		t.Fatalf("opaque whiteout is legal: %v", err)
	}
	if containsString(report.FinalFiles, "etc/drop-old") {
		t.Fatalf("opaque dir must hide lower-layer children: %v", report.FinalFiles)
	}
	if !containsString(report.FinalFiles, "etc/fresh") {
		t.Fatalf("upper-layer file under opaque dir missing: %v", report.FinalFiles)
	}
	if !containsString(report.FinalFiles, "top.txt") {
		t.Fatalf("opaque marker must not affect sibling paths: %v", report.FinalFiles)
	}
}

func TestDeviceNodesRejected(t *testing.T) {
	cases := []struct {
		name     string
		typeflag byte
	}{
		{"block device", tar.TypeBlock},
		{"char device", tar.TypeChar},
	}
	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			f := newFixture(t)
			f.configUser = "appuser"
			f.addLayer(t, []tarEntry{
				deviceEntry("dev/danger", tc.typeflag),
			})
			f.write(t, nil)

			_, err := Audit(f.root)
			expectViolation(t, err, ViolationDeviceNode)
		})
	}
}

func TestSUIDSGIDDetected(t *testing.T) {
	f := newFixture(t)
	f.configUser = "appuser"
	f.addLayer(t, []tarEntry{
		dirEntry("bin/"),
		regEntry("bin/suid-tool", 0o4755, []byte("suid")),
		regEntry("bin/sgid-tool", 0o2755, []byte("sgid")),
		regEntry("bin/normal", 0o755, []byte("ok")),
	})
	f.write(t, nil)

	report, err := Audit(f.root)
	if err != nil {
		t.Fatalf("suid/sgid are baseline findings, not hard errors: %v", err)
	}
	var suid, sgid bool
	for _, finding := range report.Findings {
		if finding.Code != ViolationSUIDSGID {
			continue
		}
		switch finding.Subject {
		case "bin/suid-tool":
			suid = true
		case "bin/sgid-tool":
			sgid = true
		}
	}
	if !suid || !sgid {
		t.Fatalf("expected suid and sgid findings, got %+v", report.Findings)
	}
}

func TestRootUserPolicyFindings(t *testing.T) {
	cases := []struct {
		name string
		user string
	}{
		{"empty user defaults to root", ""},
		{"uid zero", "0"},
		{"root name", "root"},
		{"root with group", "root:0"},
		{"uid zero with group", "0:0"},
	}
	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			f := validMultiLayerFixture(t, tc.user)
			f.write(t, nil)

			report, err := Audit(f.root)
			if err != nil {
				t.Fatalf("user policy is a baseline finding: %v", err)
			}
			expectFinding(t, report, ViolationRootUser)
		})
	}
}

func TestExplicitNonRootUserPasses(t *testing.T) {
	f := validMultiLayerFixture(t, "1000:1000")
	f.write(t, nil)

	report, err := Audit(f.root)
	if err != nil {
		t.Fatalf("non-root image must pass: %v", err)
	}
	noFinding(t, report, ViolationRootUser)
}

func TestSymlinkLoopDoesNotHang(t *testing.T) {
	f := newFixture(t)
	f.configUser = "appuser"
	f.addLayer(t, []tarEntry{
		dirEntry("loop/"),
		symlinkEntry("loop/a", "b"),
		symlinkEntry("loop/b", "a"),
	})
	// 经循环链接写入必须快速失败而不是无限循环。
	f.addLayer(t, []tarEntry{
		regEntry("loop/a/x", 0o644, []byte("x")),
	})
	f.write(t, nil)

	_, err := Audit(f.root)
	expectViolation(t, err, ViolationSymlinkEscape)
}
