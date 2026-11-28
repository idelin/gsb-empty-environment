package ociaudit

import (
	"archive/tar"
	"os"
	"path/filepath"
	"strings"
	"testing"
)

// validMultiLayerFixture 构建一个合法的三层镜像：
// 层 0 创建目录与普通文件；层 1 用单文件 whiteout 删除一个文件、
// 用 opaque 标记遮蔽目录旧内容后重写；层 2 追加新文件与合法相对符号链接。
func validMultiLayerFixture(t *testing.T, user string) *fixture {
	t.Helper()
	f := newFixture(t)
	f.configUser = user

	f.addLayer(t, []tarEntry{
		dirEntry("app/"),
		regEntry("app/bin/tool", 0o755, []byte("tool-v1")),
		regEntry("app/cfg/settings.json", 0o644, []byte(`{"v":1}`)),
		regEntry("app/old.txt", 0o644, []byte("old")),
	})
	f.addLayer(t, []tarEntry{
		// 单文件 whiteout：app/old.txt 应从合并视图消失。
		whiteoutEntry("app/.wh.old.txt", tar.TypeReg, 0, ""),
		// opaque 目录遮蔽：app/cfg 下层旧内容被清空后重写。
		whiteoutEntry("app/cfg/.wh..wh..opq", tar.TypeReg, 0, ""),
		regEntry("app/cfg/settings.json", 0o644, []byte(`{"v":2}`)),
		regEntry("app/cfg/new.conf", 0o644, []byte("conf")),
	})
	f.addLayerUncompressed(t, []tarEntry{
		regEntry("app/bin/tool", 0o755, []byte("tool-v2")),
		symlinkEntry("app/rel-link", "cfg/new.conf"),
	})
	return f
}

// fsView 独立重放层合并，供断言最终视图节点。
func (f *fixture) fsView(t *testing.T, p string) (*vfsNode, bool) {
	t.Helper()
	fs := newVirtualFS()
	for idx, blob := range f.layers {
		desc := Descriptor{MediaType: f.layerMedia[idx], Digest: f.layerDigests[idx], Size: f.layerSizes[idx]}
		if _, err := extractLayer(fs, blob, desc, idx, "test"); err != nil {
			t.Fatalf("extract layer %d: %v", idx, err)
		}
	}
	return fs.nodeAt(p)
}

func TestAuditValidMultiLayerImage(t *testing.T) {
	f := validMultiLayerFixture(t, "appuser:1000")
	f.write(t, nil)

	report, err := Audit(f.root)
	if err != nil {
		t.Fatalf("expected clean audit, got %v", err)
	}
	if len(report.Layers) != 3 {
		t.Fatalf("expected 3 layer reports, got %d", len(report.Layers))
	}
	if report.Layers[0].DiffID != f.diffIDs[0] {
		t.Fatalf("diff_id mismatch: report=%s want=%s", report.Layers[0].DiffID, f.diffIDs[0])
	}
	if report.Layers[1].Whiteouts != 2 {
		t.Fatalf("expected 2 whiteouts in layer 1, got %d", report.Layers[1].Whiteouts)
	}
	if !containsString(report.Layers[1].OpaqueDirs, "app/cfg") {
		t.Fatalf("expected opaque marker on app/cfg, got %v", report.Layers[1].OpaqueDirs)
	}

	if containsString(report.FinalFiles, "app/old.txt") {
		t.Fatalf("whited-out file app/old.txt still present: %v", report.FinalFiles)
	}
	if !containsString(report.FinalFiles, "app/cfg/new.conf") {
		t.Fatalf("expected post-opaque file app/cfg/new.conf, got %v", report.FinalFiles)
	}
	node, ok := f.fsView(t, "app/bin/tool")
	if !ok || node.kind != nodeRegular {
		t.Fatalf("expected merged regular node app/bin/tool, got %+v ok=%v", node, ok)
	}
	noFinding(t, report, ViolationSUIDSGID)
	noFinding(t, report, ViolationRootUser)
}

func TestBlobDigestTamperDetected(t *testing.T) {
	f := validMultiLayerFixture(t, "appuser")
	f.write(t, func(plan *layoutPlan) {
		plan.blobContentMutator = map[string][]byte{
			f.layerDigests[0]: buildTar(t, []tarEntry{
				regEntry("tampered.txt", 0o644, []byte("attacker")),
			}),
		}
	})

	_, err := Audit(f.root)
	expectViolation(t, err, ViolationDigestMismatch)
}

func TestBlobSizeTamperDetected(t *testing.T) {
	f := validMultiLayerFixture(t, "appuser")
	f.write(t, func(plan *layoutPlan) {
		plan.layerSizes[0] = plan.layerSizes[0] + 999
	})

	_, err := Audit(f.root)
	expectViolation(t, err, ViolationSizeMismatch)
}

func TestWeakDigestAlgorithmRejected(t *testing.T) {
	f := validMultiLayerFixture(t, "appuser")
	f.write(t, func(plan *layoutPlan) {
		plan.layerDigests[0] = "sha1:da39a3ee5e6b4b0d3255bfef95601890afd80709"
	})

	_, err := Audit(f.root)
	expectViolation(t, err, ViolationUnsupportedAlgorithm)
}

func TestDiffIDMismatchRejected(t *testing.T) {
	f := validMultiLayerFixture(t, "appuser")
	f.write(t, func(plan *layoutPlan) {
		plan.diffIDs[1] = sha256Prefix + strings.Repeat("0", 64)
	})

	_, err := Audit(f.root)
	expectViolation(t, err, ViolationDiffIDMismatch)
}

func TestLayerCountMismatchRejected(t *testing.T) {
	f := validMultiLayerFixture(t, "appuser")
	f.write(t, func(plan *layoutPlan) {
		plan.diffIDs = plan.diffIDs[:2]
	})

	_, err := Audit(f.root)
	expectViolation(t, err, ViolationLayerCountMismatch)
}

func TestMissingBlobRejected(t *testing.T) {
	f := validMultiLayerFixture(t, "appuser")
	f.write(t, nil)
	if err := removeBlob(f.root, f.layerDigests[2]); err != nil {
		t.Fatalf("remove blob: %v", err)
	}

	_, err := Audit(f.root)
	expectViolation(t, err, ViolationBlobMissing)
}

func TestUnknownMediaTypeRejected(t *testing.T) {
	f := validMultiLayerFixture(t, "appuser")
	f.write(t, func(plan *layoutPlan) {
		plan.layerMedia[0] = "application/vnd.evil.layer+tar"
	})

	_, err := Audit(f.root)
	expectViolation(t, err, ViolationUnknownMediaType)
}

func TestDuplicateJSONKeyRejected(t *testing.T) {
	f := validMultiLayerFixture(t, "appuser")
	f.write(t, func(plan *layoutPlan) {
		plan.overrideIndexJSON = []byte(
			`{"schemaVersion":2,"manifests":[],"manifests":[]}`)
	})

	_, err := Audit(f.root)
	expectViolation(t, err, ViolationDuplicateJSONKey)
}

func TestUnsupportedLayoutVersionRejected(t *testing.T) {
	f := validMultiLayerFixture(t, "appuser")
	f.write(t, func(plan *layoutPlan) {
		plan.layout.ImageLayoutVersion = "0.1.0"
	})

	_, err := Audit(f.root)
	expectViolation(t, err, ViolationLayoutVersion)
}

func TestUnknownJSONFieldRejected(t *testing.T) {
	f := validMultiLayerFixture(t, "appuser")
	f.write(t, func(plan *layoutPlan) {
		plan.overrideIndexJSON = []byte(
			`{"schemaVersion":2,"manifests":[],"sneaky":"x"}`)
	})

	_, err := Audit(f.root)
	expectViolation(t, err, ViolationUnknownJSONField)
}

func removeBlob(root, digest string) error {
	_, hexPart, _ := strings.Cut(digest, ":")
	return os.Remove(filepath.Join(root, "blobs", "sha256", hexPart))
}
