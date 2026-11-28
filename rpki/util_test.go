package rpki

import (
	"crypto/sha256"
	"net/netip"
	"os"
	"path/filepath"
	"testing"
)

func mustPrefix(t *testing.T, cidr string) netip.Prefix {
	t.Helper()
	p, err := netip.ParsePrefix(cidr)
	if err != nil {
		t.Fatalf("parse prefix %q: %v", cidr, err)
	}
	return p
}

func roaPrefix(cidr string) ROAPrefix {
	p, err := netip.ParsePrefix(cidr)
	if err != nil {
		panic(err)
	}
	afi := uint16(AFIIPv4)
	if p.Addr().Is6() {
		afi = AFIIPv6
	}
	return ROAPrefix{AFI: afi, Prefix: p.Masked()}
}

func hashEntries(t *testing.T, dir string, names ...string) []ManifestEntry {
	t.Helper()
	out := make([]ManifestEntry, 0, len(names))
	for _, name := range names {
		data, err := os.ReadFile(filepath.Join(dir, name))
		if err != nil {
			t.Fatalf("read %s: %v", name, err)
		}
		sum := sha256.Sum256(data)
		out = append(out, ManifestEntry{Name: name, Hash: sum[:]})
	}
	return out
}

func writeFile(t *testing.T, dir, name string, data []byte) {
	t.Helper()
	if err := os.WriteFile(filepath.Join(dir, name), data, 0o600); err != nil {
		t.Fatalf("write %s: %v", name, err)
	}
}
