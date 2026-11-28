package ociaudit

import "fmt"

// ViolationCode 标识审计过程中发现的具体违例类别。
type ViolationCode string

const (
	ViolationUnsupportedAlgorithm ViolationCode = "digest_algorithm_not_allowed"
	ViolationDigestMismatch       ViolationCode = "digest_mismatch"
	ViolationSizeMismatch         ViolationCode = "size_mismatch"
	ViolationUnknownMediaType     ViolationCode = "unknown_media_type"
	ViolationDuplicateJSONKey     ViolationCode = "duplicate_json_key"
	ViolationUnknownJSONField     ViolationCode = "unknown_json_field"
	ViolationInvalidJSON          ViolationCode = "invalid_json"
	ViolationLayoutVersion        ViolationCode = "unsupported_oci_layout_version"
	ViolationDiffIDMismatch       ViolationCode = "diff_id_mismatch"
	ViolationLayerCountMismatch   ViolationCode = "layer_count_mismatch"
	ViolationBlobMissing          ViolationCode = "blob_missing"
	ViolationUnsupportedCompress  ViolationCode = "unsupported_layer_compression"
	ViolationUnsafePath           ViolationCode = "unsafe_tar_path"
	ViolationDeviceNode           ViolationCode = "device_node_forbidden"
	ViolationHardlinkTarget       ViolationCode = "unsafe_hardlink_target"
	ViolationSymlinkEscape        ViolationCode = "symlink_escape"
	ViolationMalformedWhiteout    ViolationCode = "malformed_whiteout"
	ViolationSUIDSGID             ViolationCode = "suid_sgid_file"
	ViolationRootUser             ViolationCode = "root_user_forbidden"
)

// Violation 是结构化审计错误，携带稳定的错误码与上下文，便于调用方使用
// errors.As 按类别判定，或直接展示 Detail。
type Violation struct {
	Code    ViolationCode
	Subject string
	Detail  string
}

func (e *Violation) Error() string {
	if e.Subject == "" {
		return fmt.Sprintf("ociaudit: %s: %s", e.Code, e.Detail)
	}
	return fmt.Sprintf("ociaudit: %s: %s: %s", e.Code, e.Subject, e.Detail)
}

func violation(code ViolationCode, subject, detail string) error {
	return &Violation{Code: code, Subject: subject, Detail: detail}
}

func violationf(code ViolationCode, subject, format string, args ...any) error {
	return &Violation{Code: code, Subject: subject, Detail: fmt.Sprintf(format, args...)}
}
