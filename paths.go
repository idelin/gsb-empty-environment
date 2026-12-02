package chm

import (
	"strings"
	"unicode/utf8"
)

// riskyPathExtensions marks executable/script-like stream names that deserve
// a structured payload marker in a mail-gateway context.
var riskyPathExtensions = map[string]string{
	"exe": "executable", "dll": "library", "com": "executable", "scr": "screensaver",
	"msi": "installer", "msp": "installer", "bat": "batch-script", "cmd": "batch-script",
	"ps1": "powershell", "psm1": "powershell", "vbs": "vbscript", "vbe": "vbscript",
	"js": "javascript", "jse": "javascript", "wsf": "script-host", "wsh": "script-host",
	"hta": "html-application", "lnk": "shortcut", "ocx": "activex", "sys": "driver",
	"cpl": "control-panel", "jar": "java-archive", "apk": "android-package",
	"app": "application", "sh": "shell-script", "py": "python", "pl": "perl",
	"rb": "ruby", "php": "php-script", "asp": "active-server-page", "aspx": "active-server-page",
}

func riskyExtension(name string) (string, bool) {
	base := name
	if i := strings.LastIndexByte(name, '/'); i >= 0 {
		base = name[i+1:]
	}
	dot := strings.LastIndexByte(base, '.')
	if dot < 0 || dot == len(base)-1 {
		return "", false
	}
	ext := strings.ToLower(base[dot+1:])
	kind, ok := riskyPathExtensions[ext]
	return kind, ok
}

// pathIssue is one normalized path-policy violation.
type pathIssue struct {
	code     FindingCode
	severity Severity
	details  map[string]any
	message  string
}

// validatePathName applies the ordinary-file path invariants to a single
// name. System streams ("::" prefix) are handled by the caller and skip the
// absolute-path/traversal rules.
func validatePathName(name string, maxPathBytes int, strict bool) []pathIssue {
	var issues []pathIssue
	if !utf8.ValidString(name) {
		issues = append(issues, pathIssue{CodePathInvalidUTF8, SeverityHigh, nil,
			"directory path is not valid UTF-8"})
	}
	if strings.IndexByte(name, 0) >= 0 {
		issues = append(issues, pathIssue{CodePathNulByte, SeverityCritical, nil,
			"directory path contains a NUL byte"})
	}
	if len(name) > maxPathBytes {
		issues = append(issues, pathIssue{CodePathTooLong, SeverityMedium,
			map[string]any{"length": len(name), "limit": maxPathBytes},
			sprintf("directory path length %d exceeds policy limit %d", len(name), maxPathBytes)})
	}
	if strict {
		if !strings.HasPrefix(name, "/") {
			issues = append(issues, pathIssue{CodePathNotAbsolute, SeverityHigh, nil,
				sprintf("ordinary CHM path %q must start with '/'", name)})
		}
		if strings.Contains(name, `\`) {
			issues = append(issues, pathIssue{CodePathBackslash, SeverityHigh, nil,
				sprintf("ordinary CHM path %q contains a backslash separator", name)})
		}
		for _, segment := range strings.Split(name, "/") {
			switch segment {
			case "..":
				issues = append(issues, pathIssue{CodePathTraversalSegment, SeverityCritical,
					map[string]any{"segment": segment},
					sprintf("path %q contains a '..' traversal segment", name)})
			case ".":
				issues = append(issues, pathIssue{CodePathDotSegment, SeverityMedium,
					map[string]any{"segment": segment},
					sprintf("path %q contains a '.' current-directory segment", name)})
			}
		}
	}
	return issues
}

// auditPaths enforces path normalization invariants on every directory entry:
// UTF-8 validity, absence of NUL/backslash, absolute "/" prefix for ordinary
// streams, no "."/".." traversal segments, case-fold collision and high-risk
// payload marking. System streams (names beginning with "::") are exempt from
// the absolute-path/traversal rules because they are the CHM DataSpace
// metadata namespace.
func (s *scanner) auditPaths() {
	if len(s.files) == 0 {
		return
	}
	seenFold := make(map[string]string, len(s.files))
	for i := range s.files {
		f := &s.files[i]
		name := f.Name
		system := strings.HasPrefix(name, "::")
		if system {
			f.Flags = appendUniqueFlag(f.Flags, "system_stream")
		}

		if !system {
			for _, issue := range validatePathName(name, s.pol.MaxPathBytes, s.pol.strictPathsEnabled()) {
				s.add(issue.code, issue.severity, 0, name, f.Chunk, issue.details, "%s", issue.message)
			}
		} else {
			// System streams still get UTF-8 / NUL / length sanity checks.
			for _, issue := range validatePathName(name, s.pol.MaxPathBytes, false) {
				s.add(issue.code, issue.severity, 0, name, f.Chunk, issue.details, "%s", issue.message)
			}
		}

		key := foldLower(name)
		if first, ok := seenFold[key]; ok && first != name {
			f.Flags = appendUniqueFlag(f.Flags, "case_fold_conflict")
			s.add(CodePathCaseFoldConflict, SeverityHigh, 0, name, f.Chunk,
				map[string]any{"first_path": first, "conflicting_path": name, "fold_key": key},
				"case-fold path override conflict: %q and %q resolve to the same case-insensitive path",
				first, name)
		} else {
			seenFold[key] = name
		}

		if !system {
			if kind, ok := riskyExtension(name); ok {
				f.Flags = appendUniqueFlag(f.Flags, "high_risk_payload:"+kind)
				s.add(CodePayloadRiskMark, SeverityLow, 0, name, f.Chunk,
					map[string]any{"kind": kind, "extension": strings.ToLower(fileExt(name))},
					"high-risk payload marker: %s is a %s stream", name, kind)
			}
		}
	}
}

func fileExt(name string) string {
	base := name
	if i := strings.LastIndexByte(name, '/'); i >= 0 {
		base = name[i+1:]
	}
	if dot := strings.LastIndexByte(base, '.'); dot >= 0 {
		return base[dot+1:]
	}
	return ""
}

func appendUniqueFlag(flags []string, flag string) []string {
	for _, existing := range flags {
		if existing == flag {
			return flags
		}
	}
	return append(flags, flag)
}
