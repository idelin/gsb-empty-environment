package ociaudit

import (
	"os"
	"path/filepath"
	"strings"
)

// Finding 是最终合并视图 / 配置层面的非阻断式基线违例。
type Finding struct {
	Code    ViolationCode
	Subject string
	Detail  string
}

// LayerResult 暴露单层审计摘要。
type LayerResult struct {
	Digest     string
	DiffID     string
	Whiteouts  int
	OpaqueDirs []string
	EntryCount int
}

// AuditReport 是一次完整审计的结构化结果。
type AuditReport struct {
	Root           string
	ManifestDigest string
	ConfigDigest   string
	Layers         []LayerResult
	FinalFiles     []string // 最终合并视图中的普通文件（字典序）
	Findings       []Finding
}

// Audit 对 root 指向的 OCI Image Layout 目录执行完整审计。
// 任何完整性/解包安全违例都会以 *Violation 错误返回（可用 errors.As 分类）；
// SUID/SGID 与 root 用户等基线违例记录在报告 Findings 中。
func Audit(root string) (*AuditReport, error) {
	a := &auditor{root: root}
	if err := a.run(); err != nil {
		return nil, err
	}
	return a.report, nil
}

type auditor struct {
	root        string
	report      *AuditReport
	fs          *virtualFS
	imageConfig *ImageConfig
}

func (a *auditor) run() error {
	a.report = &AuditReport{Root: a.root}
	a.fs = newVirtualFS()

	if err := a.checkLayoutFile(); err != nil {
		return err
	}
	index, err := a.readIndex()
	if err != nil {
		return err
	}
	manifest, manifestDigest, err := a.selectManifest(index)
	if err != nil {
		return err
	}
	if err := a.auditManifest(manifest, manifestDigest); err != nil {
		return err
	}
	a.collectBaselineFindings()
	return nil
}

// checkLayoutFile 校验 oci-layout 存在且版本钉为 1.0.0。
func (a *auditor) checkLayoutFile() error {
	data, err := a.readFile("oci-layout")
	if err != nil {
		return err
	}
	var layout LayoutFile
	if err := decodeStrictJSON(data, &layout, "oci-layout"); err != nil {
		return err
	}
	if layout.ImageLayoutVersion != supportedLayoutVersion {
		return violationf(ViolationLayoutVersion, "oci-layout",
			"imageLayoutVersion %q is not supported, require %q",
			layout.ImageLayoutVersion, supportedLayoutVersion)
	}
	return nil
}

// readIndex 严格解析 index.json 并校验其媒体类型。
func (a *auditor) readIndex() (*ImageIndex, error) {
	data, err := a.readFile("index.json")
	if err != nil {
		return nil, err
	}
	var index ImageIndex
	if err := decodeStrictJSON(data, &index, "index.json"); err != nil {
		return nil, err
	}
	if index.MediaType != "" && index.MediaType != MediaImageIndex {
		return nil, violationf(ViolationUnknownMediaType, "index.json",
			"index mediaType %q is not a known OCI image index type", index.MediaType)
	}
	if index.SchemaVersion != 2 {
		return nil, violationf(ViolationInvalidJSON, "index.json",
			"schemaVersion must be 2, got %d", index.SchemaVersion)
	}
	if len(index.Manifests) == 0 {
		return nil, violation(ViolationInvalidJSON, "index.json", "index contains no manifest descriptors")
	}
	return &index, nil
}

// selectManifest 从 index 中定位 Image Manifest；支持嵌套 Image Index 递归。
func (a *auditor) selectManifest(index *ImageIndex) (*ImageManifest, string, error) {
	for _, desc := range index.Manifests {
		if err := a.verifyDescriptorMediaType(desc, "index.json", MediaImageManifest, MediaImageIndex); err != nil {
			return nil, "", err
		}
	}

	for _, desc := range index.Manifests {
		if desc.MediaType == MediaImageIndex {
			nested, err := a.readNestedIndex(desc)
			if err != nil {
				return nil, "", err
			}
			manifest, digest, err := a.selectManifest(nested)
			if err != nil {
				return nil, "", err
			}
			return manifest, digest, nil
		}
		if desc.MediaType == MediaImageManifest || desc.MediaType == "" {
			manifest, err := a.readManifest(desc)
			if err != nil {
				return nil, "", err
			}
			return manifest, desc.Digest, nil
		}
	}
	return nil, "", violation(ViolationUnknownMediaType, "index.json",
		"no OCI image manifest descriptor found in index")
}

// readNestedIndex 读取并严格解析嵌套 index，同时钉扎其 blob 完整性。
func (a *auditor) readNestedIndex(desc Descriptor) (*ImageIndex, error) {
	data, err := a.readBlob(desc, "nested image index")
	if err != nil {
		return nil, err
	}
	var nested ImageIndex
	if err := decodeStrictJSON(data, &nested, desc.Digest); err != nil {
		return nil, err
	}
	if nested.MediaType != "" && nested.MediaType != MediaImageIndex {
		return nil, violationf(ViolationUnknownMediaType, desc.Digest,
			"nested index mediaType %q is invalid", nested.MediaType)
	}
	return &nested, nil
}

// readManifest 读取、严格解析并钉扎 Image Manifest。
func (a *auditor) readManifest(desc Descriptor) (*ImageManifest, error) {
	data, err := a.readBlob(desc, "image manifest")
	if err != nil {
		return nil, err
	}
	var manifest ImageManifest
	if err := decodeStrictJSON(data, &manifest, desc.Digest); err != nil {
		return nil, err
	}
	if manifest.MediaType != "" && manifest.MediaType != MediaImageManifest {
		return nil, violationf(ViolationUnknownMediaType, desc.Digest,
			"manifest mediaType %q is not a known OCI manifest type", manifest.MediaType)
	}
	if manifest.SchemaVersion != 2 {
		return nil, violationf(ViolationInvalidJSON, desc.Digest,
			"manifest schemaVersion must be 2, got %d", manifest.SchemaVersion)
	}
	return &manifest, nil
}

// auditManifest 钉扎 config 与全部层 blob，并完成 diff_ids 与解包审计。
func (a *auditor) auditManifest(manifest *ImageManifest, manifestDigest string) error {
	a.report.ManifestDigest = manifestDigest

	if err := a.verifyDescriptorMediaType(manifest.Config, "manifest.config", MediaImageConfig); err != nil {
		return err
	}
	configData, err := a.readBlob(manifest.Config, "image config")
	if err != nil {
		return err
	}
	var config ImageConfig
	// Config 携带大量运行时字段，启用重复键拒绝但保留未知字段容忍度。
	if err := decodeConfigJSON(configData, &config, manifest.Config.Digest); err != nil {
		return err
	}
	if config.RootFS.Type != "layers" {
		return violationf(ViolationInvalidJSON, manifest.Config.Digest,
			"rootfs.type must be %q, got %q", "layers", config.RootFS.Type)
	}
	a.report.ConfigDigest = manifest.Config.Digest
	a.imageConfig = &config

	if len(manifest.Layers) != len(config.RootFS.DiffIDs) {
		return violationf(ViolationLayerCountMismatch, manifestDigest,
			"manifest declares %d layers but config rootfs.diff_ids has %d entries",
			len(manifest.Layers), len(config.RootFS.DiffIDs))
	}
	if len(manifest.Layers) == 0 {
		return violation(ViolationLayerCountMismatch, manifestDigest,
			"image manifest declares no filesystem layers")
	}

	for idx, layerDesc := range manifest.Layers {
		if err := a.verifyDescriptorMediaType(layerDesc, "manifest.layers",
			MediaLayerTar, MediaLayerTarGzip); err != nil {
			return err
		}
		// 先校验 diff_id 本身为合法 sha256，防止配置侧算法降级。
		if _, err := validateSHA256Digest(config.RootFS.DiffIDs[idx], manifest.Config.Digest); err != nil {
			return violationf(ViolationDiffIDMismatch, manifest.Config.Digest,
				"diff_ids[%d] is invalid: %v", idx, err)
		}

		raw, err := a.readBlob(layerDesc, "image layer")
		if err != nil {
			return err
		}
		subject := "layer " + layerDesc.Digest
		layerInfo, err := extractLayer(a.fs, raw, layerDesc, idx, subject)
		if err != nil {
			return err
		}
		if layerInfo.DiffID != config.RootFS.DiffIDs[idx] {
			return violationf(ViolationDiffIDMismatch, manifest.Config.Digest,
				"layer %d unpacked diff_id %s does not match config diff_ids[%d] %s",
				idx, layerInfo.DiffID, idx, config.RootFS.DiffIDs[idx])
		}
		a.report.Layers = append(a.report.Layers, LayerResult{
			Digest:     layerDesc.Digest,
			DiffID:     layerInfo.DiffID,
			Whiteouts:  layerInfo.Whiteouts,
			OpaqueDirs: append([]string(nil), layerInfo.OpaqueDirs...),
			EntryCount: layerInfo.EntryCount,
		})
	}

	a.report.FinalFiles = a.fs.regularFiles()
	return nil
}

// verifyDescriptorMediaType 确保 descriptor 的 mediaType 位于允许集合内。
func (a *auditor) verifyDescriptorMediaType(desc Descriptor, subject string, allowed ...string) error {
	for _, media := range allowed {
		if desc.MediaType == media {
			return nil
		}
	}
	// 空 mediaType 仅在 index 顶层 manifest descriptor 上按 OCI 容错处理，
	// 其余位置一律拒绝。
	if desc.MediaType == "" && subject == "index.json" && containsString(allowed, MediaImageManifest) {
		return nil
	}
	return violationf(ViolationUnknownMediaType, subject,
		"descriptor %q uses unknown mediaType %q", desc.Digest, desc.MediaType)
}

// readBlob 按 sha256 digest 定位 blob，校验实际摘要与声明 size 精确匹配。
func (a *auditor) readBlob(desc Descriptor, kind string) ([]byte, error) {
	rel, err := blobPath(desc.Digest, kind)
	if err != nil {
		return nil, err
	}
	if desc.Size < 0 {
		return nil, violationf(ViolationSizeMismatch, desc.Digest, "declared size %d is negative", desc.Size)
	}
	data, err := a.readFile(rel)
	if err != nil {
		return nil, err
	}
	actualDigest := sha256Prefix + sha256Hex(data)
	if actualDigest != desc.Digest {
		return nil, violationf(ViolationDigestMismatch, desc.Digest,
			"actual blob digest %s does not match descriptor", actualDigest)
	}
	if int64(len(data)) != desc.Size {
		return nil, violationf(ViolationSizeMismatch, desc.Digest,
			"actual blob size %d does not match declared size %d", len(data), desc.Size)
	}
	return data, nil
}

// readFile 读取布局内文件，拒绝任何逃出 root 的路径。
func (a *auditor) readFile(rel string) ([]byte, error) {
	cleanRoot, err := filepath.Abs(a.root)
	if err != nil {
		return nil, err
	}
	target := filepath.Join(cleanRoot, filepath.FromSlash(rel))
	if !isWithin(cleanRoot, target) {
		return nil, violationf(ViolationUnsafePath, rel, "path escapes the OCI layout root")
	}
	data, err := os.ReadFile(target)
	if err != nil {
		if os.IsNotExist(err) {
			return nil, violationf(ViolationBlobMissing, rel, "required file does not exist: %v", err)
		}
		return nil, err
	}
	return data, nil
}

func isWithin(base, target string) bool {
	rel, err := filepath.Rel(base, target)
	if err != nil {
		return false
	}
	return rel == "." || (rel != ".." && !strings.HasPrefix(rel, ".."+string(filepath.Separator)))
}

func containsString(items []string, want string) bool {
	for _, item := range items {
		if item == want {
			return true
		}
	}
	return false
}
