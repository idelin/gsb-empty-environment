package grllgr

import "fmt"

// Community is a BGP well-known or private community value.
type Community uint32

const (
	CommunityNoExport        Community = 0xFFFFFF01
	CommunityNoAdvertise     Community = 0xFFFFFF02
	CommunityNoExportSubconf Community = 0xFFFFFF03

	// CommunityLLGRStale is assigned by RFC 9494 to long-lived stale paths.
	CommunityLLGRStale Community = 0xFFFF0006

	// CommunityNoLLGR marks prefixes that must not enter LLGR retention.
	CommunityNoLLGR Community = 0xFFFF0007
)

// String renders a community as AS:value, using 65535 for well-known values.
func (c Community) String() string {
	if c&0xFFFF0000 == 0xFFFF0000 {
		return fmt.Sprintf("65535:%d", uint32(c)&0xFFFF)
	}
	return fmt.Sprintf("%d:%d", uint32(c)>>16, uint32(c)&0xFFFF)
}

// HasCommunity reports whether list contains want.
func HasCommunity(list []Community, want Community) bool {
	for _, community := range list {
		if community == want {
			return true
		}
	}
	return false
}

// AddCommunity returns a copy of list containing add exactly once.
func AddCommunity(list []Community, add Community) []Community {
	out := append([]Community(nil), list...)
	if !HasCommunity(out, add) {
		out = append(out, add)
	}
	return out
}

// RemoveCommunity returns a copy of list without remove.
func RemoveCommunity(list []Community, remove Community) []Community {
	out := make([]Community, 0, len(list))
	for _, community := range list {
		if community != remove {
			out = append(out, community)
		}
	}
	return out
}
