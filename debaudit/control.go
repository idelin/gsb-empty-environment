package debaudit

import (
	"archive/tar"
	"encoding/hex"
	"errors"
	"fmt"
	"io"
	"regexp"
	"strings"
)

var (
	packageNamePattern  = regexp.MustCompile(`^[a-z0-9][a-z0-9+\-.]+$`)
	architecturePattern = regexp.MustCompile(`^[a-z0-9][a-z0-9\-]*$`)
)

// maintainerScripts is the root-level whitelist of maintainer script names.
var maintainerScripts = map[string]bool{
	"preinst":  true,
	"postinst": true,
	"prerm":    true,
	"postrm":   true,
}

// controlInfo holds everything learned from control.tar.
type controlInfo struct {
	fields  map[string]string
	scripts []ScriptInfo
	// md5sums is nil when control.tar has no md5sums manifest.
	md5sums map[string][]byte
}

// auditControl verifies the structure and metadata of control.tar.
func auditControl(tr *tarReader, pol *policy) (*controlInfo, error) {
	info := &controlInfo{
		fields: make(map[string]string),
	}
	seen := make(map[string]bool)
	foundControl := false

	for {
		header, err := tr.Next()
		if err == io.EOF {
			break
		}
		if err != nil {
			return nil, fmt.Errorf("control.tar: read entry: %w", err)
		}

		// PAX/GNU metadata headers are consumed by archive/tar; guard anyway.
		if header.Typeflag == tar.TypeXGlobalHeader || header.Typeflag == tar.TypeXHeader {
			continue
		}

		cleaned, err := safeTarPath(header.Name)
		if err != nil {
			return nil, fmt.Errorf("control.tar: entry %q: %w", header.Name, err)
		}
		if seen[cleaned] {
			return nil, fmt.Errorf("control.tar: duplicate entry %q", cleaned)
		}
		seen[cleaned] = true

		switch header.Typeflag {
		case tar.TypeDir:
			continue
		case tar.TypeReg, tar.TypeRegA:
			// Regular files are the only non-directory entry type permitted
			// inside control.tar.
		case tar.TypeSymlink:
			return nil, fmt.Errorf("control.tar: symlink entry %q is forbidden", cleaned)
		case tar.TypeLink:
			return nil, fmt.Errorf("control.tar: hard link entry %q is forbidden", cleaned)
		case tar.TypeBlock, tar.TypeChar:
			return nil, fmt.Errorf("control.tar: device node entry %q is forbidden", cleaned)
		case tar.TypeFifo:
			return nil, fmt.Errorf("control.tar: fifo entry %q is forbidden", cleaned)
		default:
			return nil, fmt.Errorf("control.tar: unsupported entry type %q for %q", string(header.Typeflag), cleaned)
		}

		data, err := limitedCopy(tr, pol.cfg.MaxMemberBytes)
		if err != nil {
			return nil, fmt.Errorf("control.tar: entry %q: %w", cleaned, err)
		}

		switch {
		case cleaned == "control":
			foundControl = true
			fields, err := parseControlFields(data)
			if err != nil {
				return nil, fmt.Errorf("control.tar: control: %w", err)
			}
			info.fields = fields
		case cleaned == "md5sums":
			info.md5sums, err = parseMD5Sums(data)
			if err != nil {
				return nil, fmt.Errorf("control.tar: md5sums: %w", err)
			}
		case isRootMaintainerScript(cleaned):
			if err := auditMaintainerScript(cleaned, header, data, pol); err != nil {
				return nil, err
			}
			info.scripts = append(info.scripts, ScriptInfo{
				Name: cleaned,
				Mode: header.Mode,
				Size: int64(len(data)),
			})
		}
	}

	if !foundControl {
		return nil, errors.New("control.tar: required regular file \"control\" is missing")
	}
	return info, nil
}

// isRootMaintainerScript reports whether cleaned is a maintainer script placed
// directly at the archive root.
func isRootMaintainerScript(cleaned string) bool {
	return !strings.Contains(cleaned, "/") && maintainerScripts[cleaned]
}

// parseControlFields parses the first RFC 822 stanza of the control file and
// rejects duplicate or conflicting keys plus invalid package identifiers.
func parseControlFields(data []byte) (map[string]string, error) {
	fields := make(map[string]string)
	lines := strings.Split(string(data), "\n")
	var lastKey string

	for _, line := range lines {
		if line == "" {
			// A blank line ends the first stanza; ignore anything beyond it.
			if lastKey != "" {
				break
			}
			continue
		}
		if line[0] == ' ' || line[0] == '\t' {
			if lastKey == "" {
				return nil, errors.New("continuation line without a field")
			}
			fields[lastKey] += "\n" + line
			continue
		}

		colon := strings.IndexByte(line, ':')
		if colon <= 0 {
			return nil, fmt.Errorf("malformed control line %q", line)
		}
		key := line[:colon]
		if strings.ContainsAny(key, " \t") {
			return nil, fmt.Errorf("whitespace in control field name %q", key)
		}
		if _, exists := fields[key]; exists {
			return nil, fmt.Errorf("duplicate control field %q", key)
		}
		value := strings.TrimSpace(line[colon+1:])
		fields[key] = value
		lastKey = key
	}

	for _, required := range []string{"Package", "Version", "Architecture"} {
		value, ok := fields[required]
		if !ok || value == "" {
			return nil, fmt.Errorf("required control field %q is missing", required)
		}
	}

	packageName := fields["Package"]
	if !packageNamePattern.MatchString(packageName) {
		return nil, fmt.Errorf("illegal package name %q", packageName)
	}
	if !architecturePattern.MatchString(fields["Architecture"]) {
		return nil, fmt.Errorf("illegal architecture %q", fields["Architecture"])
	}
	return fields, nil
}

// auditMaintainerScript checks the type, permission bits and content of a
// maintainer script against the configured policy.
func auditMaintainerScript(name string, header *tar.Header, data []byte, pol *policy) error {
	const specialBits = 0o6000
	if header.Mode&specialBits != 0 {
		return fmt.Errorf("control.tar: maintainer script %q must not carry setuid/setgid/sticky bits", name)
	}
	if header.Mode&0o111 == 0 {
		return fmt.Errorf("control.tar: maintainer script %q is not executable", name)
	}
	for _, pattern := range pol.forbiddenPatterns {
		if pattern.Match(data) {
			return fmt.Errorf("control.tar: maintainer script %q matches forbidden pattern %q", name, pattern.String())
		}
	}
	return nil
}

// parseMD5Sums parses an md5sums manifest ("<hex32>  path" per line) into a
// path-to-digest map. Duplicate or malformed entries are rejected.
func parseMD5Sums(data []byte) (map[string][]byte, error) {
	manifest := make(map[string][]byte)
	for lineIndex, rawLine := range strings.Split(string(data), "\n") {
		if rawLine == "" {
			continue
		}
		fields := strings.Fields(rawLine)
		if len(fields) != 2 {
			return nil, fmt.Errorf("line %d is malformed", lineIndex+1)
		}
		digestText, path := fields[0], fields[1]
		if len(digestText) != 32 {
			return nil, fmt.Errorf("line %d: digest must be 32 hex characters", lineIndex+1)
		}
		digest, err := hex.DecodeString(digestText)
		if err != nil {
			return nil, fmt.Errorf("line %d: invalid hex digest", lineIndex+1)
		}
		cleaned, err := safeTarPath(path)
		if err != nil {
			return nil, fmt.Errorf("line %d: %w", lineIndex+1, err)
		}
		if _, exists := manifest[cleaned]; exists {
			return nil, fmt.Errorf("line %d: duplicate path %q", lineIndex+1, cleaned)
		}
		manifest[cleaned] = digest
	}
	if len(manifest) == 0 {
		return nil, errors.New("md5sums manifest is empty")
	}
	return manifest, nil
}
