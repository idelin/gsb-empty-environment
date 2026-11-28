package ociaudit

import (
	"archive/tar"
	"bytes"
	"compress/gzip"
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"errors"
	"os"
	"path/filepath"
	"strings"
	"testing"
)

// tarEntry 描述测试用 tar 层中的一个条目。
type tarEntry struct {
	name     string
	typeflag byte
	linkname string
	mode     int64
	size     int64
	payload  []byte
}

func dirEntry(name string, mode ...int64) tarEntry {
	m := int64(0o755)
	if len(mode) > 0 {
		m = mode[0]
	}
	return tarEntry{name: name, typeflag: tar.TypeDir, mode: m}
}

func regEntry(name string, mode int64, payload []byte) tarEntry {
	return tarEntry{name: name, typeflag: tar.TypeReg, mode: mode, payload: payload, size: int64(len(payload))}
}

func symlinkEntry(name, target string) tarEntry {
	return tarEntry{name: name, typeflag: tar.TypeSymlink, linkname: target, mode: 0o777}
}

func hardlinkEntry(name, target string) tarEntry {
	return tarEntry{name: name, typeflag: tar.TypeLink, linkname: target, mode: 0o644}
}

func whiteoutEntry(name string, typeflag byte, size int64, linkname string) tarEntry {
	entry := tarEntry{name: name, typeflag: typeflag, mode: 0o644, size: size, linkname: linkname}
	if size > 0 {
		entry.payload = []byte(strings.Repeat("X", int(size)))
	}
	return entry
}

func deviceEntry(name string, typeflag byte) tarEntry {
	return tarEntry{name: name, typeflag: typeflag, mode: 0o660}
}

// buildTar 把条目编码为未压缩 tar 字节流。
func buildTar(t *testing.T, entries []tarEntry) []byte {
	t.Helper()
	var buf bytes.Buffer
	tw := tar.NewWriter(&buf)
	for _, entry := range entries {
		hdr := &tar.Header{
			Name:     entry.name,
			Mode:     entry.mode,
			Typeflag: entry.typeflag,
			Linkname: entry.linkname,
			Size:     entry.size,
		}
		if hdr.Size == 0 && len(entry.payload) > 0 {
			hdr.Size = int64(len(entry.payload))
		}
		if err := tw.WriteHeader(hdr); err != nil {
			t.Fatalf("write tar header %q: %v", entry.name, err)
		}
		if len(entry.payload) > 0 {
			if _, err := tw.Write(entry.payload); err != nil {
				t.Fatalf("write tar payload %q: %v", entry.name, err)
			}
		}
	}
	if err := tw.Close(); err != nil {
		t.Fatalf("close tar: %v", err)
	}
	return buf.Bytes()
}

func gzipBytes(t *testing.T, raw []byte) []byte {
	t.Helper()
	var buf bytes.Buffer
	zw := gzip.NewWriter(&buf)
	if _, err := zw.Write(raw); err != nil {
		t.Fatalf("gzip write: %v", err)
	}
	if err := zw.Close(); err != nil {
		t.Fatalf("gzip close: %v", err)
	}
	return buf.Bytes()
}

// fixture 聚合一次测试镜像构建的可变状态。
type fixture struct {
	root         string
	layers       [][]byte // 压缩/原始 tar 字节
	layerMedia   []string
	diffIDs      []string
	layerDigests []string
	layerSizes   []int64
	layout       *LayoutFile
	configUser   string
	lastPlan     *layoutPlan
}

func newFixture(t *testing.T) *fixture {
	t.Helper()
	root := t.TempDir()
	f := &fixture{
		root:   root,
		layout: &LayoutFile{ImageLayoutVersion: supportedLayoutVersion},
	}
	return f
}

// addLayer 编码并登记一个 tar 层（默认 gzip 压缩）。
func (f *fixture) addLayer(t *testing.T, entries []tarEntry) {
	t.Helper()
	f.addLayerWithCompression(t, entries, true)
}

func (f *fixture) addLayerUncompressed(t *testing.T, entries []tarEntry) {
	t.Helper()
	f.addLayerWithCompression(t, entries, false)
}

func (f *fixture) addLayerWithCompression(t *testing.T, entries []tarEntry, gzipCompress bool) {
	t.Helper()
	rawTar := buildTar(t, entries)

	sum := sha256.Sum256(rawTar)
	f.diffIDs = append(f.diffIDs, sha256Prefix+hex.EncodeToString(sum[:]))

	blob := rawTar
	media := MediaLayerTar
	if gzipCompress {
		blob = gzipBytes(t, rawTar)
		media = MediaLayerTarGzip
	}
	blobSum := sha256.Sum256(blob)
	f.layers = append(f.layers, blob)
	f.layerMedia = append(f.layerMedia, media)
	f.layerDigests = append(f.layerDigests, sha256Prefix+hex.EncodeToString(blobSum[:]))
	f.layerSizes = append(f.layerSizes, int64(len(blob)))
}

// write 生成完整 OCI Image Layout。允许 mutate 钩子在落盘前篡改文档/blob。
func (f *fixture) write(t *testing.T, mutate func(plan *layoutPlan)) {
	t.Helper()

	plan := &layoutPlan{
		root:         f.root,
		layerBlobs:   f.layers,
		layerMedia:   append([]string(nil), f.layerMedia...),
		layerDigests: append([]string(nil), f.layerDigests...),
		layerSizes:   append([]int64(nil), f.layerSizes...),
		diffIDs:      append([]string(nil), f.diffIDs...),
		configUser:   f.configUser,
		layout:       *f.layout,
	}
	if mutate != nil {
		mutate(plan)
	}
	f.lastPlan = plan
	plan.materialize(t)
}

// layoutPlan 承载最终落盘内容，使测试可篡改任意字段。
type layoutPlan struct {
	root         string
	layerBlobs   [][]byte
	layerMedia   []string
	layerDigests []string
	layerSizes   []int64
	diffIDs      []string
	configUser   string
	layout       LayoutFile

	// 覆盖项
	overrideConfigJSON   []byte
	overrideManifestJSON []byte
	overrideIndexJSON    []byte
	overrideLayoutJSON   []byte
	blobContentMutator   map[string][]byte // digest -> 替换内容
	manifestDescriptor   Descriptor
	configDescriptor     Descriptor
}

func (p *layoutPlan) materialize(t *testing.T) {
	t.Helper()
	if err := os.MkdirAll(filepath.Join(p.root, "blobs", "sha256"), 0o755); err != nil {
		t.Fatalf("mkdir blobs: %v", err)
	}

	config := ImageConfig{
		Architecture: "amd64",
		OS:           "linux",
		RootFS:       RootFS{Type: "layers", DiffIDs: p.diffIDs},
		Config:       ConfigSection{User: p.configUser},
	}
	configJSON := mustJSON(t, config)
	if p.overrideConfigJSON != nil {
		configJSON = p.overrideConfigJSON
	}
	configDigest, configSize := p.writeBlob(t, configJSON)

	layerDescs := make([]Descriptor, 0, len(p.layerBlobs))
	for i, blob := range p.layerBlobs {
		declaredDigest := p.layerDigests[i]
		if replacement, ok := p.blobContentMutator[declaredDigest]; ok {
			// 把替换内容写到“声明摘要”对应的路径，使文件存在但实际
			// SHA-256 与 descriptor 钉扎值不一致，触发 digest_mismatch。
			p.writeBlobAtDeclaredDigest(t, replacement, declaredDigest)
		} else {
			p.writeBlobBytes(t, blob)
		}
		layerDescs = append(layerDescs, Descriptor{
			MediaType: p.layerMedia[i],
			Digest:    declaredDigest,
			Size:      p.layerSizes[i],
		})
	}

	manifest := ImageManifest{
		SchemaVersion: 2,
		MediaType:     MediaImageManifest,
		Config: Descriptor{
			MediaType: MediaImageConfig,
			Digest:    configDigest,
			Size:      configSize,
		},
		Layers: layerDescs,
	}
	manifestJSON := mustJSON(t, manifest)
	if p.overrideManifestJSON != nil {
		manifestJSON = p.overrideManifestJSON
	}
	manifestDigest, manifestSize := p.writeBlob(t, manifestJSON)
	p.manifestDescriptor = Descriptor{
		MediaType: MediaImageManifest,
		Digest:    manifestDigest,
		Size:      manifestSize,
	}
	p.configDescriptor = Descriptor{
		MediaType: MediaImageConfig,
		Digest:    configDigest,
		Size:      configSize,
	}

	index := ImageIndex{
		SchemaVersion: 2,
		MediaType:     MediaImageIndex,
		Manifests: []Descriptor{{
			MediaType: MediaImageManifest,
			Digest:    manifestDigest,
			Size:      manifestSize,
		}},
	}
	indexJSON := mustJSON(t, index)
	if p.overrideIndexJSON != nil {
		indexJSON = p.overrideIndexJSON
	}
	writeLayoutFile(t, filepath.Join(p.root, "index.json"), indexJSON)

	layoutJSON := mustJSON(t, p.layout)
	if p.overrideLayoutJSON != nil {
		layoutJSON = p.overrideLayoutJSON
	}
	writeLayoutFile(t, filepath.Join(p.root, "oci-layout"), layoutJSON)
}

func (p *layoutPlan) writeBlob(t *testing.T, data []byte) (string, int64) {
	t.Helper()
	return p.writeBlobBytes(t, data)
}

func (p *layoutPlan) writeBlobBytes(t *testing.T, data []byte) (string, int64) {
	t.Helper()
	sum := sha256.Sum256(data)
	digest := sha256Prefix + hex.EncodeToString(sum[:])
	target := filepath.Join(p.root, "blobs", "sha256", hex.EncodeToString(sum[:]))
	if err := os.WriteFile(target, data, 0o644); err != nil {
		t.Fatalf("write blob %s: %v", digest, err)
	}
	return digest, int64(len(data))
}

func mustJSON(t *testing.T, v any) []byte {
	t.Helper()
	data, err := json.Marshal(v)
	if err != nil {
		t.Fatalf("marshal json: %v", err)
	}
	return data
}

func writeLayoutFile(t *testing.T, path string, data []byte) {
	t.Helper()
	if err := os.WriteFile(path, data, 0o644); err != nil {
		t.Fatalf("write %s: %v", path, err)
	}
}

func (p *layoutPlan) writeBlobAtDeclaredDigest(t *testing.T, data []byte, digest string) {
	t.Helper()
	_, hexPart, _ := strings.Cut(digest, ":")
	target := filepath.Join(p.root, "blobs", "sha256", hexPart)
	if err := os.WriteFile(target, data, 0o644); err != nil {
		t.Fatalf("write tampered blob %s: %v", digest, err)
	}
}

// expectViolation 断言 err 为指定类别的 *Violation。
func expectViolation(t *testing.T, err error, code ViolationCode) *Violation {
	t.Helper()
	if err == nil {
		t.Fatalf("expected violation %s, got nil", code)
	}
	var v *Violation
	if !errors.As(err, &v) {
		t.Fatalf("expected *Violation %s, got %T: %v", code, err, err)
	}
	if v.Code != code {
		t.Fatalf("expected violation code %s, got %s (%v)", code, v.Code, err)
	}
	return v
}

func expectFinding(t *testing.T, report *AuditReport, code ViolationCode) Finding {
	t.Helper()
	for _, finding := range report.Findings {
		if finding.Code == code {
			return finding
		}
	}
	t.Fatalf("expected finding %s, report contains %+v", code, report.Findings)
	return Finding{}
}

func noFinding(t *testing.T, report *AuditReport, code ViolationCode) {
	t.Helper()
	for _, finding := range report.Findings {
		if finding.Code == code {
			t.Fatalf("did not expect finding %s, got %+v", code, finding)
		}
	}
}
