package sparql

import "strings"

// splitPrefixedName splits an already UCHAR/PN_LOCAL_ESC-normalized lexical
// spelling into prefix and local name.
func splitPrefixedName(text string) (prefix string, local string, blank bool, ok bool) {
	colon := strings.IndexByte(text, ':')
	if colon < 0 {
		return "", "", false, false
	}
	prefix = text[:colon]
	local = text[colon+1:]
	if prefix == "_" {
		return "_", local, true, true
	}
	return prefix, local, false, true
}
