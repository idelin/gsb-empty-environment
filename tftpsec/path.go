package tftpsec

import (
	"errors"
	"fmt"
	"path"
	"path/filepath"
	"strings"
)

// MaxFilenameLength bounds the decoded filename length to keep resource use
// predictable. TFTP itself carries strings inside UDP datagrams.
const MaxFilenameLength = 1024

// ErrUnsafePath is returned when a TFTP filename violates the root-boundary
// policy (empty name, control characters, separators, absolute paths or
// ".." traversal).
var ErrUnsafePath = errors.New("tftpsec: unsafe filename")

// ValidateFilename performs syntactic security checks on an untrusted TFTP
// filename. It rejects empty names, NUL/control/DEL bytes, backslashes
// (Windows separator / traversal vector), absolute paths (leading "/") and
// Windows drive prefixes such as "C:". Lexical ".." containment is enforced
// by ResolvePath.
func ValidateFilename(name string) error {
	if name == "" {
		return fmt.Errorf("%w: empty filename", ErrUnsafePath)
	}
	if len(name) > MaxFilenameLength {
		return fmt.Errorf("%w: filename too long (%d > %d)", ErrUnsafePath, len(name), MaxFilenameLength)
	}
	for i := 0; i < len(name); i++ {
		c := name[i]
		if c < 0x20 || c == 0x7f {
			return fmt.Errorf("%w: control character 0x%02x at byte %d", ErrUnsafePath, c, i)
		}
	}
	if strings.IndexByte(name, '\\') >= 0 {
		return fmt.Errorf("%w: backslash separator is not allowed", ErrUnsafePath)
	}
	if strings.HasPrefix(name, "/") {
		return fmt.Errorf("%w: absolute path is not allowed", ErrUnsafePath)
	}
	if len(name) >= 2 && isASCIILetter(name[0]) && name[1] == ':' {
		return fmt.Errorf("%w: drive-letter prefix is not allowed", ErrUnsafePath)
	}
	// Reject every literal parent-directory segment. Lexical normalization is
	// still performed by ResolvePath as defense in depth for direct callers.
	for _, elem := range strings.Split(name, "/") {
		if elem == ".." {
			return fmt.Errorf("%w: parent-directory segment '..' is not allowed", ErrUnsafePath)
		}
	}
	return nil
}

func isASCIILetter(c byte) bool {
	return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')
}

// ResolvePath strictly normalizes the untrusted TFTP name and guarantees the
// resulting absolute path stays inside root. The TFTP wire namespace uses '/'
// as the only separator (backslashes are rejected by ValidateFilename), so
// path.Clean provides deterministic lexical normalization before joining with
// the OS filesystem root.
//
// Examples (root=/srv/tftp):
//
//	"firmware.bin"            -> "/srv/tftp/firmware.bin"
//	"./firmware.bin"          -> "/srv/tftp/firmware.bin"
//	"dir/../firmware.bin"     -> "/srv/tftp/firmware.bin"
//	"../etc/passwd"           -> error
//	"a/../../etc/passwd"      -> error
//	"/etc/passwd"             -> error
func ResolvePath(root, name string) (string, error) {
	if err := ValidateFilename(name); err != nil {
		return "", err
	}
	rootAbs, err := filepath.Abs(root)
	if err != nil {
		return "", fmt.Errorf("tftpsec: resolve root %q: %w", root, err)
	}
	rootAbs = filepath.Clean(rootAbs)

	clean := path.Clean(name)
	switch clean {
	case ".", "/", "..":
		return "", fmt.Errorf("%w: filename %q resolves outside the root", ErrUnsafePath, name)
	}
	if clean == ".." || strings.HasPrefix(clean, "../") {
		return "", fmt.Errorf("%w: filename %q escapes the root via parent directory", ErrUnsafePath, name)
	}
	if path.IsAbs(clean) {
		return "", fmt.Errorf("%w: filename %q is absolute after normalization", ErrUnsafePath, name)
	}

	full := filepath.Join(rootAbs, filepath.FromSlash(clean))
	rel, err := filepath.Rel(rootAbs, full)
	if err != nil {
		return "", fmt.Errorf("%w: root boundary check failed: %v", ErrUnsafePath, err)
	}
	if rel == ".." || filepath.IsAbs(rel) || strings.HasPrefix(rel, ".."+string(filepath.Separator)) {
		return "", fmt.Errorf("%w: resolved path %q escapes root %q", ErrUnsafePath, clean, rootAbs)
	}
	return full, nil
}

// RelativeName returns the slash-separated path of full relative to root, or
// an error if full is outside root. It is mainly useful to test doubles and
// logging.
func RelativeName(root, full string) (string, error) {
	rootAbs, err := filepath.Abs(root)
	if err != nil {
		return "", err
	}
	rel, err := filepath.Rel(filepath.Clean(rootAbs), filepath.Clean(full))
	if err != nil {
		return "", err
	}
	if rel == ".." || strings.HasPrefix(rel, ".."+string(filepath.Separator)) || filepath.IsAbs(rel) {
		return "", fmt.Errorf("%w: %q outside %q", ErrUnsafePath, full, rootAbs)
	}
	return filepath.ToSlash(rel), nil
}
