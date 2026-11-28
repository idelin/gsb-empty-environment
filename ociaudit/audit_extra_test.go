package ociaudit

import (
	"archive/tar"
	"os"
	"path/filepath"
	"testing"
)

func TestNestedImageIndexAccepted(t *testing.T) {
	f := validMultiLayerFixture(t, "appuser")
	f.write(t, nil)

	// 落盘后构造嵌套 image index blob，再把顶层 index.json 指向它。
	nested := ImageIndex{
		SchemaVersion: 2,
		MediaType:     MediaImageIndex,
		Manifests: []Descriptor{{
			MediaType: MediaImageManifest,
			Digest:    f.lastPlan.manifestDescriptor.Digest,
			Size:      f.lastPlan.manifestDescriptor.Size,
		}},
	}
	nestedDigest, nestedSize := f.lastPlan.writeBlob(t, mustJSON(t, nested))
	writeLayoutFile(t, filepath.Join(f.root, "index.json"), mustJSON(t, ImageIndex{
		SchemaVersion: 2,
		MediaType:     MediaImageIndex,
		Manifests: []Descriptor{{
			MediaType: MediaImageIndex,
			Digest:    nestedDigest,
			Size:      nestedSize,
		}},
	}))

	report, err := Audit(f.root)
	if err != nil {
		t.Fatalf("nested image index audit failed: %v", err)
	}
	if len(report.Layers) != 3 {
		t.Fatalf("expected 3 layers via nested index, got %d", len(report.Layers))
	}
}

func TestFifoAndHardlinkUnpackSafely(t *testing.T) {
	f := newFixture(t)
	f.configUser = "appuser"
	f.addLayer(t, []tarEntry{
		dirEntry("run/"),
		regEntry("run/source", 0o644, []byte("payload")),
		{name: "run/pipe", typeflag: tar.TypeFifo, mode: 0o600},
		hardlinkEntry("run/link", "run/source"),
	})
	f.write(t, nil)

	report, err := Audit(f.root)
	if err != nil {
		t.Fatalf("fifo and in-root hardlink must be allowed: %v", err)
	}
	if !containsString(report.FinalFiles, "run/link") {
		t.Fatalf("hardlink missing from merged view: %v", report.FinalFiles)
	}
	node, ok := f.fsView(t, "run/link")
	if !ok || node.hardlinkOf != "run/source" {
		t.Fatalf("hardlink metadata wrong: %+v ok=%v", node, ok)
	}
	if node, ok := f.fsView(t, "run/pipe"); !ok || node.kind != nodeFifo {
		t.Fatalf("fifo node missing: %+v ok=%v", node, ok)
	}
}

func TestMalformedJSONDocumentsRejected(t *testing.T) {
	f := validMultiLayerFixture(t, "appuser")
	f.write(t, nil)

	indexPath := filepath.Join(f.root, "index.json")
	original, err := os.ReadFile(indexPath)
	if err != nil {
		t.Fatalf("read index: %v", err)
	}
	corrupt := append(append([]byte{}, original...), []byte("{broken")...)
	if err := os.WriteFile(indexPath, corrupt, 0o644); err != nil {
		t.Fatalf("corrupt index: %v", err)
	}
	if _, err := Audit(f.root); err == nil {
		t.Fatal("corrupted index.json must fail strict parsing")
	}
}

func TestLayoutFileMissingRejected(t *testing.T) {
	f := validMultiLayerFixture(t, "appuser")
	f.write(t, nil)
	if err := os.Remove(filepath.Join(f.root, "oci-layout")); err != nil {
		t.Fatalf("remove oci-layout: %v", err)
	}
	if _, err := Audit(f.root); err == nil {
		t.Fatal("missing oci-layout must fail the audit")
	}
}

func TestEmptyWhiteoutAtRootWorks(t *testing.T) {
	f := newFixture(t)
	f.configUser = "appuser"
	f.addLayer(t, []tarEntry{
		regEntry("scratch.txt", 0o644, []byte("tmp")),
	})
	f.addLayer(t, []tarEntry{
		whiteoutEntry(".wh.scratch.txt", tar.TypeReg, 0, ""),
	})
	f.write(t, nil)

	report, err := Audit(f.root)
	if err != nil {
		t.Fatalf("root-level whiteout must be legal: %v", err)
	}
	if containsString(report.FinalFiles, "scratch.txt") {
		t.Fatalf("root whiteout failed: %v", report.FinalFiles)
	}
}

func TestOpaqueWhiteoutAtRootRejected(t *testing.T) {
	f := newFixture(t)
	f.configUser = "appuser"
	f.addLayer(t, []tarEntry{
		regEntry("x", 0o644, []byte("x")),
	})
	f.addLayer(t, []tarEntry{
		whiteoutEntry(".wh..wh..opq", tar.TypeReg, 0, ""),
	})
	f.write(t, nil)

	_, err := Audit(f.root)
	expectViolation(t, err, ViolationMalformedWhiteout)
}

func TestConfigDuplicateKeyRejected(t *testing.T) {
	f := validMultiLayerFixture(t, "appuser")
	f.write(t, func(plan *layoutPlan) {
		plan.overrideConfigJSON = []byte(
			`{"architecture":"amd64","os":"linux","rootfs":{"type":"layers","diff_ids":[]},"rootfs":{"type":"layers","diff_ids":[]}}`)
	})

	_, err := Audit(f.root)
	expectViolation(t, err, ViolationDuplicateJSONKey)
}

func TestCorruptGzipLayerRejected(t *testing.T) {
	f := validMultiLayerFixture(t, "appuser")
	f.write(t, func(plan *layoutPlan) {
		// 第一层声明 gzip，但替换为不含 gzip 魔数的伪造内容。
		plan.blobContentMutator = map[string][]byte{
			plan.layerDigests[0]: []byte("not-a-real-gzip-stream-at-all"),
		}
	})

	_, err := Audit(f.root)
	// 摘要先失配；即使绕过摘要，gzip 魔数检查也会拒绝该层。
	if err == nil {
		t.Fatal("corrupt gzip layer must fail the audit")
	}
}
