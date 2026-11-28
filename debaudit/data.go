package debaudit

import (
	"archive/tar"
	"crypto/md5"
	"encoding/hex"
	"errors"
	"fmt"
	"io"
	"strings"
)

// nodeKind identifies the virtual filesystem object type built during
// simulated extraction.
type nodeKind int

const (
	nodeDir nodeKind = iota
	nodeFile
	nodeSymlink
)

// fsNode is one entry of the simulated extraction filesystem.
type fsNode struct {
	kind nodeKind
	// link is populated only for symlink nodes.
	link string
}

// auditData simulates extraction of data.tar in strict entry order and
// applies every path, permission, symlink and checksum rule.
//
// It returns the ordered list of regular-file paths, the list of in-root
// symlinks and whether the md5sums manifest (when present) fully verified.
func auditData(tr *tarReader, md5sums map[string][]byte, pol *policy) ([]string, []string, bool, error) {
	nodes := make(map[string]*fsNode)
	var files []string
	var symlinks []string
	verified := make(map[string]bool, len(md5sums))

	for {
		header, err := tr.Next()
		if err == io.EOF {
			break
		}
		if err != nil {
			return nil, nil, false, fmt.Errorf("data.tar: read entry: %w", err)
		}

		if header.Typeflag == tar.TypeXGlobalHeader || header.Typeflag == tar.TypeXHeader {
			continue
		}

		cleaned, err := safeTarPath(header.Name)
		if err != nil {
			return nil, nil, false, fmt.Errorf("data.tar: entry %q: %w", header.Name, err)
		}
		if nodes[cleaned] != nil {
			return nil, nil, false, fmt.Errorf("data.tar: duplicate path %q creates extraction ambiguity", cleaned)
		}

		switch header.Typeflag {
		case tar.TypeDir:
			if err := ensureRealParent(nodes, cleaned); err != nil {
				return nil, nil, false, err
			}
			nodes[cleaned] = &fsNode{kind: nodeDir}

		case tar.TypeReg, tar.TypeRegA:
			if err := ensureRealParent(nodes, cleaned); err != nil {
				return nil, nil, false, err
			}
			if err := checkFileMode(cleaned, header.Mode, pol); err != nil {
				return nil, nil, false, err
			}
			digest, err := hashMember(tr, header.Size, pol)
			if err != nil {
				return nil, nil, false, fmt.Errorf("data.tar: entry %q: %w", cleaned, err)
			}
			if err := checkMD5(md5sums, cleaned, digest, verified); err != nil {
				return nil, nil, false, err
			}
			nodes[cleaned] = &fsNode{kind: nodeFile}
			files = append(files, cleaned)

		case tar.TypeSymlink:
			target, err := validateSymlink(cleaned, header.Linkname, pol)
			if err != nil {
				return nil, nil, false, err
			}
			if err := ensureRealParent(nodes, cleaned); err != nil {
				return nil, nil, false, err
			}
			nodes[cleaned] = &fsNode{kind: nodeSymlink, link: target}
			symlinks = append(symlinks, cleaned)

		case tar.TypeLink:
			if err := ensureRealParent(nodes, cleaned); err != nil {
				return nil, nil, false, err
			}
			target, err := safeTarPath(header.Linkname)
			if err != nil {
				return nil, nil, false, fmt.Errorf("data.tar: hard link %q: %w", cleaned, err)
			}
			targetNode := nodes[target]
			if targetNode == nil || targetNode.kind != nodeFile {
				return nil, nil, false, fmt.Errorf("data.tar: hard link %q target %q is not an existing regular file", cleaned, target)
			}
			if err := checkFileMode(cleaned, header.Mode, pol); err != nil {
				return nil, nil, false, err
			}
			if md5sums != nil {
				expected, ok := md5sums[cleaned]
				if !ok {
					return nil, nil, false, fmt.Errorf("data.tar: hard link %q is absent from md5sums manifest", cleaned)
				}
				// A hard link shares inode bytes with its target, so the
				// target's digest must also satisfy the link's manifest entry.
				targetDigest, ok := md5sums[target]
				if !ok || !equalDigest(targetDigest, expected) {
					return nil, nil, false, fmt.Errorf("data.tar: hard link %q digest does not match md5sums", cleaned)
				}
				verified[cleaned] = true
			}
			nodes[cleaned] = &fsNode{kind: nodeFile}
			files = append(files, cleaned)

		case tar.TypeBlock, tar.TypeChar:
			return nil, nil, false, fmt.Errorf("data.tar: device node %q is forbidden", cleaned)
		case tar.TypeFifo:
			return nil, nil, false, fmt.Errorf("data.tar: fifo %q is forbidden", cleaned)
		default:
			return nil, nil, false, fmt.Errorf("data.tar: unsupported entry type %q for %q", string(header.Typeflag), cleaned)
		}
	}

	if md5sums != nil {
		if len(verified) != len(md5sums) {
			for path := range md5sums {
				if !verified[path] {
					return nil, nil, false, fmt.Errorf("md5sums: manifest entry %q has no matching data.tar file", path)
				}
			}
		}
		return files, symlinks, true, nil
	}
	return files, symlinks, false, nil
}

// ensureRealParent walks every ancestor of cleaned and rejects extraction
// through a symlinked directory, which is the symlink-replacement primitive
// used to redirect writes onto host directories.
func ensureRealParent(nodes map[string]*fsNode, cleaned string) error {
	parent := parentDir(cleaned)
	for ancestor := parent; ancestor != ""; ancestor = parentDir(ancestor) {
		node := nodes[ancestor]
		if node != nil && node.kind == nodeSymlink {
			return fmt.Errorf("data.tar: path %q traverses symlinked directory %q", cleaned, ancestor)
		}
		if node != nil && node.kind != nodeDir && node.kind != nodeSymlink {
			return fmt.Errorf("data.tar: path %q conflicts with non-directory ancestor %q", cleaned, ancestor)
		}
	}
	return nil
}

// checkFileMode rejects setuid/setgid bits unless the virtual path is
// explicitly whitelisted.
func checkFileMode(cleaned string, mode int64, pol *policy) error {
	const suidSgid = 0o6000
	if mode&suidSgid != 0 && !pol.suidWhitelist[cleaned] {
		return fmt.Errorf("data.tar: file %q carries forbidden setuid/setgid bits", cleaned)
	}
	return nil
}

// validateSymlink rejects absolute or root-escaping symlink targets and
// returns the normalized in-root target for relative links.
func validateSymlink(cleaned, linkname string, pol *policy) (string, error) {
	if linkname == "" {
		return "", fmt.Errorf("data.tar: symlink %q has empty target", cleaned)
	}
	if linkname[0] == '/' {
		if pol.cfg.AllowAbsoluteSymlinks {
			return linkname, nil
		}
		return "", fmt.Errorf("data.tar: symlink %q has absolute target %q", cleaned, linkname)
	}

	base := parentDir(cleaned)
	resolved := cleanSlashPath(base + "/" + linkname)
	escapes := false
	for _, component := range strings.Split(linkname, "/") {
		if component == ".." {
			escapes = true
			break
		}
	}
	if resolved == ".." || hasPrefixComponent(resolved, "..") || escapes {
		if pol.cfg.AllowAbsoluteSymlinks {
			return linkname, nil
		}
		return "", fmt.Errorf("data.tar: symlink %q target %q escapes the package root", cleaned, linkname)
	}
	return resolved, nil
}

// hashMember streams one regular file through MD5 while enforcing the size
// budget and the header-declared length.
func hashMember(r io.Reader, declaredSize int64, pol *policy) ([]byte, error) {
	if declaredSize < 0 || declaredSize > pol.cfg.MaxMemberBytes {
		return nil, errors.New("file size exceeds configured limit")
	}
	hasher := md5.New()
	limited := io.LimitReader(r, pol.cfg.MaxMemberBytes+1)
	written, err := io.Copy(hasher, limited)
	if err != nil {
		return nil, err
	}
	if written > pol.cfg.MaxMemberBytes {
		return nil, errors.New("file exceeds configured size limit")
	}
	if declaredSize >= 0 && written != declaredSize {
		return nil, fmt.Errorf("declared size %d does not match %d streamed bytes", declaredSize, written)
	}
	return hasher.Sum(nil), nil
}

// checkMD5 compares a file digest with the manifest when one exists.
func checkMD5(md5sums map[string][]byte, cleaned string, digest []byte, verified map[string]bool) error {
	if md5sums == nil {
		return nil
	}
	expected, ok := md5sums[cleaned]
	if !ok {
		return fmt.Errorf("md5sums: file %q is not listed in the manifest", cleaned)
	}
	if !equalDigest(expected, digest) {
		return fmt.Errorf("md5sums: file %q digest mismatch (want %s, got %s)",
			cleaned, hex.EncodeToString(expected), hex.EncodeToString(digest))
	}
	verified[cleaned] = true
	return nil
}

// equalDigest compares two raw MD5 digests.
func equalDigest(a, b []byte) bool {
	if len(a) != len(b) {
		return false
	}
	for index := range a {
		if a[index] != b[index] {
			return false
		}
	}
	return true
}

// parentDir returns the slash-separated parent path, or "" at the root.
func parentDir(cleaned string) string {
	for index := len(cleaned) - 1; index >= 0; index-- {
		if cleaned[index] == '/' {
			return cleaned[:index]
		}
	}
	return ""
}

// hasPrefixComponent reports whether path's first component equals component.
func hasPrefixComponent(path, component string) bool {
	if path == component {
		return true
	}
	prefix := component + "/"
	return len(path) > len(prefix) && path[:len(prefix)] == prefix
}
