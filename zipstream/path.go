package zipstream

import "strings"

// ValidateName performs audit-grade path safety checks on a ZIP entry name.
//
// ZIP formally uses '/' as the path separator, but extraction gateways on
// Windows and many archive tools also treat '\\' as a separator. Both are
// therefore split here. The check rejects:
//
//   - NUL bytes that can smuggle path truncation;
//   - absolute POSIX-style paths ("/etc/passwd");
//   - Windows drive-qualified paths ("C:\\Windows\\x") and UNC paths
//     ("\\\\server\\share");
//   - any ".." path component at any nesting depth, including forged
//     nested forms such as "dir/../../etc/passwd" or "a\\..\\..\\b".
//
// It returns the byte offset of the offending component within name so the
// parser can report a precise stream offset.
func ValidateName(name string) (int, error) {
	if strings.IndexByte(name, 0) >= 0 {
		return 0, ErrUnsafePath
	}

	// Windows drive letter, e.g. "C:foo" or "C:/foo".
	if len(name) >= 2 && name[1] == ':' && isASCIIAlpha(name[0]) {
		return 0, ErrUnsafePath
	}
	// UNC or root-prefixed paths using either separator.
	if strings.HasPrefix(name, "/") || strings.HasPrefix(name, `\`) {
		return 0, ErrUnsafePath
	}

	componentStart := 0
	for i := 0; i <= len(name); i++ {
		if i < len(name) && name[i] != '/' && name[i] != '\\' {
			continue
		}
		component := name[componentStart:i]
		if component == ".." {
			return componentStart, ErrUnsafePath
		}
		// A leading empty component was handled above; an empty component
		// elsewhere denotes a repeated separator and is harmless for the
		// traversal audit.
		componentStart = i + 1
	}
	return -1, nil
}

func isASCIIAlpha(b byte) bool {
	return b >= 'a' && b <= 'z' || b >= 'A' && b <= 'Z'
}
