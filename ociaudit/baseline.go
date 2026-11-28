package ociaudit

import (
	"strconv"
	"strings"
)

const (
	setuidBit = 0o4000
	setgidBit = 0o2000
)

// decodeConfigJSON 解析 Image Config：仍拒绝重复键与非法 JSON，但容忍
// 运行时扩展字段（Docker 与 OCI 的配置字段长期存在超集差异）。
func decodeConfigJSON(data []byte, config *ImageConfig, subject string) error {
	if err := rejectDuplicateKeys(data, subject); err != nil {
		return err
	}
	return decodeLenientJSON(data, config, subject)
}

// collectBaselineFindings 汇总最终合并视图与镜像配置上的安全基线违例。
// config 已在完整性钉扎阶段严格解析，直接复用避免重复读盘。
func (a *auditor) collectBaselineFindings() {
	for _, filePath := range a.report.FinalFiles {
		node, ok := a.fs.nodeAt(filePath)
		if !ok {
			continue
		}
		mode := node.mode
		switch {
		case mode&setuidBit != 0 && mode&setgidBit != 0:
			a.addFinding(ViolationSUIDSGID, filePath,
				"file has both setuid and setgid bits set in the merged rootfs")
		case mode&setuidBit != 0:
			a.addFinding(ViolationSUIDSGID, filePath,
				"file has the setuid bit set in the merged rootfs")
		case mode&setgidBit != 0:
			a.addFinding(ViolationSUIDSGID, filePath,
				"file has the setgid bit set in the merged rootfs")
		}
	}
	if a.imageConfig == nil {
		a.addFinding(ViolationRootUser, a.report.ConfigDigest,
			"image config is unavailable for user policy audit")
		return
	}
	a.auditUserPolicy(a.imageConfig.Config.User)
}

// auditUserPolicy 实施非 root 准入基线：
//   - 未声明 User（空字符串）视为策略违例；
//   - "0"、"root"、"root:..."、"0:..." 等 root 身份直接拒绝；
//   - 其余显式非 root 用户视为合规。
func (a *auditor) auditUserPolicy(rawUser string) {
	userPart := rawUser
	if idx := strings.IndexByte(rawUser, ':'); idx >= 0 {
		userPart = rawUser[:idx]
	}

	switch {
	case userPart == "":
		a.addFinding(ViolationRootUser, "config.User",
			"image declares no non-root user; running as default root violates policy")
	case userPart == "0":
		a.addFinding(ViolationRootUser, "config.User",
			"image explicitly runs as UID 0 (root): "+rawUser)
	case userPart == "root":
		a.addFinding(ViolationRootUser, "config.User",
			"image explicitly runs as the root account: "+rawUser)
	case isNumericUID(userPart):
		uid, _ := strconv.Atoi(userPart)
		if uid == 0 {
			a.addFinding(ViolationRootUser, "config.User",
				"image runs as numeric root UID: "+rawUser)
		}
	default:
		// 显式非 root 用户名（如 "app"、"1000:1000"）符合基线。
		// 离线审计不依赖宿主机 NSS，避免因环境差异产生不确定结论。
	}
}

func isNumericUID(s string) bool {
	if s == "" {
		return false
	}
	for _, r := range s {
		if r < '0' || r > '9' {
			return false
		}
	}
	return true
}

func (a *auditor) addFinding(code ViolationCode, subject, detail string) {
	a.report.Findings = append(a.report.Findings, Finding{Code: code, Subject: subject, Detail: detail})
}
