package ociaudit

import (
	"crypto/sha256"
	"encoding/hex"
	"path"
	"strings"
)

// OCI 规范媒体类型白名单。任何未列出的 mediaType 均视为伪造并拒绝。
const (
	MediaOCILayout     = "application/vnd.oci.layout.header.v1+json"
	MediaImageIndex    = "application/vnd.oci.image.index.v1+json"
	MediaImageManifest = "application/vnd.oci.image.manifest.v1+json"
	MediaImageConfig   = "application/vnd.oci.image.config.v1+json"
	MediaLayerTar      = "application/vnd.oci.image.layer.v1.tar"
	MediaLayerTarGzip  = "application/vnd.oci.image.layer.v1.tar+gzip"
)

const (
	supportedLayoutVersion = "1.0.0"
	sha256Prefix           = "sha256:"
	sha256HexLen           = 64
)

// Descriptor 对应 OCI Content Descriptor。
type Descriptor struct {
	MediaType    string            `json:"mediaType"`
	Digest       string            `json:"digest"`
	Size         int64             `json:"size"`
	Annotations  map[string]string `json:"annotations,omitempty"`
	URLs         []string          `json:"urls,omitempty"`
	ArtifactType string            `json:"artifactType,omitempty"`
	Data         string            `json:"data,omitempty"`
	Platform     *Platform         `json:"platform,omitempty"`
	Subject      *Descriptor       `json:"subject,omitempty"`
}

// Platform 描述目标平台。
type Platform struct {
	Architecture string   `json:"architecture"`
	OS           string   `json:"os"`
	OSVersion    string   `json:"os.version,omitempty"`
	OSFeatures   []string `json:"os.features,omitempty"`
	Variant      string   `json:"variant,omitempty"`
	Features     []string `json:"features,omitempty"`
}

// ImageIndex 对应 index.json。
type ImageIndex struct {
	SchemaVersion int               `json:"schemaVersion"`
	MediaType     string            `json:"mediaType,omitempty"`
	ArtifactType  string            `json:"artifactType,omitempty"`
	Manifests     []Descriptor      `json:"manifests"`
	Subject       *Descriptor       `json:"subject,omitempty"`
	Annotations   map[string]string `json:"annotations,omitempty"`
}

// ImageManifest 对应 OCI Image Manifest。
type ImageManifest struct {
	SchemaVersion int               `json:"schemaVersion"`
	MediaType     string            `json:"mediaType,omitempty"`
	ArtifactType  string            `json:"artifactType,omitempty"`
	Config        Descriptor        `json:"config"`
	Layers        []Descriptor      `json:"layers"`
	Subject       *Descriptor       `json:"subject,omitempty"`
	Annotations   map[string]string `json:"annotations,omitempty"`
}

// ImageConfig 对应 OCI Image Configuration（Docker/OCI 字段超集，
// 实际仓库镜像通常带 Docker 历史字段，因此这里不启用未知字段拒绝）。
type ImageConfig struct {
	Created      string         `json:"created,omitempty"`
	Author       string         `json:"author,omitempty"`
	Architecture string         `json:"architecture,omitempty"`
	OS           string         `json:"os,omitempty"`
	OSVersion    string         `json:"os.version,omitempty"`
	Variant      string         `json:"variant,omitempty"`
	Config       ConfigSection  `json:"config,omitempty"`
	RootFS       RootFS         `json:"rootfs"`
	History      []HistoryEntry `json:"history,omitempty"`
}

// ConfigSection 是镜像运行时配置。
type ConfigSection struct {
	User         string              `json:"User,omitempty"`
	ExposedPorts map[string]struct{} `json:"ExposedPorts,omitempty"`
	Env          []string            `json:"Env,omitempty"`
	Entrypoint   []string            `json:"Entrypoint,omitempty"`
	Cmd          []string            `json:"Cmd,omitempty"`
	Volumes      map[string]struct{} `json:"Volumes,omitempty"`
	WorkingDir   string              `json:"WorkingDir,omitempty"`
	Labels       map[string]string   `json:"Labels,omitempty"`
	StopSignal   string              `json:"StopSignal,omitempty"`
	HealthCheck  *HealthConfig       `json:"Healthcheck,omitempty"`
}

// HealthConfig 描述容器健康检查。
type HealthConfig struct {
	Test        []string `json:"Test,omitempty"`
	Interval    int64    `json:"Interval,omitempty"`
	Timeout     int64    `json:"Timeout,omitempty"`
	StartPeriod int64    `json:"StartPeriod,omitempty"`
	Retries     int      `json:"Retries,omitempty"`
}

// RootFS 携带各层未压缩摘要 diff_ids。
type RootFS struct {
	Type    string   `json:"type"`
	DiffIDs []string `json:"diff_ids"`
}

// HistoryEntry 对应镜像构建历史。
type HistoryEntry struct {
	Created    string `json:"created,omitempty"`
	CreatedBy  string `json:"created_by,omitempty"`
	Author     string `json:"author,omitempty"`
	Comment    string `json:"comment,omitempty"`
	EmptyLayer bool   `json:"empty_layer,omitempty"`
}

// LayoutFile 对应 oci-layout 文件。
type LayoutFile struct {
	ImageLayoutVersion string `json:"imageLayoutVersion"`
}

// validateSHA256Digest 强制 digest 仅使用 sha256 算法且编码为合法小写十六进制。
// 返回去掉算法前缀后的十六进制摘要。
func validateSHA256Digest(digest, subject string) (string, error) {
	if digest == "" {
		return "", violation(ViolationUnsupportedAlgorithm, subject, "empty digest")
	}
	idx := strings.Index(digest, ":")
	if idx <= 0 {
		return "", violationf(ViolationUnsupportedAlgorithm, subject,
			"digest %q is missing the algorithm component", digest)
	}
	algo := digest[:idx]
	if algo != "sha256" {
		return "", violationf(ViolationUnsupportedAlgorithm, subject,
			"digest algorithm %q is not allowed; only sha256 is pinned", algo)
	}
	encoded := digest[idx+1:]
	if len(encoded) != sha256HexLen {
		return "", violationf(ViolationDigestMismatch, subject,
			"sha256 digest %q has invalid length %d", digest, len(encoded))
	}
	for _, r := range encoded {
		if !((r >= '0' && r <= '9') || (r >= 'a' && r <= 'f')) {
			return "", violationf(ViolationDigestMismatch, subject,
				"sha256 digest %q is not lowercase hexadecimal", digest)
		}
	}
	return encoded, nil
}

// blobPath 返回 digest 对应的 blobs/sha256/<hex> 路径，并确保算法目录
// 与摘要严格匹配，拒绝任何路径穿越形态。
func blobPath(digest, subject string) (string, error) {
	hexDigest, err := validateSHA256Digest(digest, subject)
	if err != nil {
		return "", err
	}
	return path.Join("blobs", "sha256", hexDigest), nil
}

// sha256Hex 计算数据的 sha256 小写十六进制摘要。
func sha256Hex(data []byte) string {
	sum := sha256.Sum256(data)
	return hex.EncodeToString(sum[:])
}
