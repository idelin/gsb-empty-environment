package debaudit

import (
	"archive/tar"
	"compress/gzip"
	"errors"
	"io"
	"strings"
)

// tarReader is the concrete archive/tar reader used across the package.
type tarReader = tar.Reader

// newTarReader constructs an archive/tar reader.
func newTarReader(r io.Reader) *tarReader {
	return tar.NewReader(r)
}

// newGzipReader wraps r with a gzip decompressor.
func newGzipReader(r io.Reader) (*gzip.Reader, error) {
	return gzip.NewReader(r)
}

// safeTarPath validates and normalizes a tar entry name against traversal and
// absolute-path escapes. The returned path is slash-separated, has no leading
// slash, no "." / ".." components and no redundant "./" prefixes.
func safeTarPath(name string) (string, error) {
	if name == "" {
		return "", errors.New("empty tar entry name")
	}
	if strings.ContainsRune(name, 0) {
		return "", errors.New("tar entry name contains NUL byte")
	}
	if strings.HasPrefix(name, "/") {
		return "", errors.New("absolute tar entry path is forbidden")
	}

	// Reject any explicit parent-directory component before normalization so
	// paths such as "a/../../etc" cannot be silently rewritten into safety.
	components := strings.Split(name, "/")
	for _, component := range components {
		if component == ".." {
			return "", errors.New("tar entry path contains parent-directory traversal")
		}
	}

	cleaned := cleanSlashPath(name)
	if cleaned == "" || cleaned == "." || strings.HasPrefix(cleaned, "../") || cleaned == ".." {
		return "", errors.New("tar entry path escapes the package root")
	}
	return cleaned, nil
}

// cleanSlashPath is a path.Clean equivalent that always uses slash semantics
// regardless of the host operating system.
func cleanSlashPath(name string) string {
	var stack []string
	for _, component := range strings.Split(name, "/") {
		switch component {
		case "", ".":
			continue
		case "..":
			if len(stack) > 0 {
				stack = stack[:len(stack)-1]
			}
		default:
			stack = append(stack, component)
		}
	}
	return strings.Join(stack, "/")
}

// limitedCopy reads at most maxBytes from r into memory, rejecting members
// that exceed the configured budget.
func limitedCopy(r io.Reader, maxBytes int64) ([]byte, error) {
	data, err := io.ReadAll(io.LimitReader(r, maxBytes+1))
	if err != nil {
		return nil, err
	}
	if int64(len(data)) > maxBytes {
		return nil, errors.New("tar member exceeds configured size limit")
	}
	return data, nil
}
