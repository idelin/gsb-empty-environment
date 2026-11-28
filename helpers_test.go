package flowspec

import (
	"fmt"
	"net/netip"
)

func mustAddr(s string) netip.Addr {
	a, err := netip.ParseAddr(s)
	if err != nil {
		panic(err)
	}
	return a
}

func dump(r *Rule) string {
	return fmt.Sprintf("AFI=%d components=%d", r.AFI, len(r.Components))
}
