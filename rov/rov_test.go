package rov

import (
	"net/netip"
	"testing"
)

func mustPrefix(t *testing.T, s string) netip.Prefix {
	t.Helper()
	p, err := netip.ParsePrefix(s)
	if err != nil {
		t.Fatalf("ParsePrefix(%q): %v", s, err)
	}
	return p
}

func mustAdd(t *testing.T, table *Table, prefix string, maxLength uint8, asn uint32) {
	t.Helper()
	if err := table.AddString(prefix, maxLength, asn); err != nil {
		t.Fatalf("AddString(%q, %d, %d): %v", prefix, maxLength, asn, err)
	}
}

func TestROVOverlappingMaxLengthAndAS0(t *testing.T) {
	table := NewTable()
	mustAdd(t, table, "10.0.0.0/8", 24, 64500)
	mustAdd(t, table, "10.0.0.0/8", 16, 64501)
	mustAdd(t, table, "10.1.0.0/16", 24, 64502)
	mustAdd(t, table, "10.2.0.0/15", 24, 0)

	tests := []struct {
		name   string
		prefix string
		origin uint32
		want   Result
	}{
		{"exact broad AS", "10.0.0.0/8", 64500, Valid},
		{"second broad AS", "10.0.0.0/8", 64501, Valid},
		{"covered but unauthorized AS", "10.0.0.0/8", 64502, Invalid},
		{"more specific match", "10.1.0.0/16", 64502, Valid},
		{"more specific inherited max", "10.1.1.0/24", 64502, Valid},
		{"maxLength boundary", "10.1.1.0/25", 64502, Invalid},
		{"AS0 overrides valid broad ROA", "10.2.0.0/24", 64500, Invalid},
		{"AS0 unrelated origin", "10.2.0.0/24", 64999, Invalid},
		{"AS0 origin query", "10.2.0.0/24", 0, Invalid},
		{"no covering ROA", "192.0.2.0/24", 64500, NotFound},
	}

	for _, tc := range tests {
		t.Run(tc.name, func(t *testing.T) {
			got := table.Validate(mustPrefix(t, tc.prefix), tc.origin)
			if got != tc.want {
				t.Fatalf("Validate(%s, AS%d) = %s, want %s", tc.prefix, tc.origin, got, tc.want)
			}
		})
	}
}

func TestAS0CoversAllMoreSpecifics(t *testing.T) {
	table := NewTable()
	mustAdd(t, table, "10.10.0.0/16", 20, 0)
	mustAdd(t, table, "10.10.0.0/16", 24, 64500)

	if got := table.Validate(mustPrefix(t, "10.10.1.0/20"), 64500); got != Invalid {
		t.Fatalf("AS0 within maxLength: got %s, want Invalid", got)
	}
	if got := table.Validate(mustPrefix(t, "10.10.1.0/24"), 64500); got != Invalid {
		t.Fatalf("AS0 beyond its maxLength: got %s, want Invalid", got)
	}
}

func TestROVIPv6AndDeletion(t *testing.T) {
	table := NewTable()
	mustAdd(t, table, "2001:db8::/32", 48, 64500)
	mustAdd(t, table, "2001:db8:1::/48", 64, 64501)
	mustAdd(t, table, "2001:db8:2::/48", 64, 0)

	tests := []struct {
		prefix string
		origin uint32
		want   Result
	}{
		{"2001:db8::/32", 64500, Valid},
		{"2001:db8:1::/48", 64501, Valid},
		{"2001:db8:1:1::/64", 64501, Valid},
		{"2001:db8:1:1::/65", 64501, Invalid},
		{"2001:db8:2::/64", 64500, Invalid},
		{"2001:db9::/32", 64500, NotFound},
	}
	for _, tc := range tests {
		if got := table.Validate(mustPrefix(t, tc.prefix), tc.origin); got != tc.want {
			t.Errorf("Validate(%s, AS%d) = %s, want %s", tc.prefix, tc.origin, got, tc.want)
		}
	}

	roa := ROA{Prefix: mustPrefix(t, "2001:db8:1::/48"), MaxLength: 64, ASN: 64501}
	if !table.Remove(roa) {
		t.Fatal("Remove existing ROA returned false")
	}
	if table.Remove(roa) {
		t.Fatal("Remove missing ROA returned true")
	}
	if got := table.Validate(mustPrefix(t, "2001:db8:1:1::/64"), 64501); got != Invalid {
		t.Fatalf("after deletion got %s, want Invalid (still covered by /32)", got)
	}
	if table.Len() != 2 {
		t.Fatalf("Len() = %d, want 2", table.Len())
	}
}

func TestROAValidationAndZeroValueTable(t *testing.T) {
	var table Table
	if err := table.Add(ROA{Prefix: mustPrefix(t, "10.0.0.0/24"), MaxLength: 20, ASN: 64500}); err == nil {
		t.Fatal("Add accepted maxLength shorter than prefix length")
	}
	if err := table.Add(ROA{Prefix: netip.Prefix{}, MaxLength: 24, ASN: 64500}); err == nil {
		t.Fatal("Add accepted invalid prefix")
	}
	if err := table.AddString("10.0.0.0/24", 0, 64500); err != nil {
		t.Fatalf("AddString default maxLength: %v", err)
	}
	got, err := table.ValidateString("10.0.0.0/24", 64500)
	if err != nil {
		t.Fatalf("ValidateString: %v", err)
	}
	if got != Valid {
		t.Fatalf("zero-value table Validate = %s, want Valid", got)
	}
	if got := table.Validate(netip.Prefix{}, 64500); got != NotFound {
		t.Fatalf("invalid query = %s, want NotFound", got)
	}
}

func TestRootPrefixAndAS0DefaultRoute(t *testing.T) {
	table := NewTable()
	mustAdd(t, table, "0.0.0.0/0", 32, 64500)
	if got := table.Validate(mustPrefix(t, "203.0.113.0/24"), 64500); got != Valid {
		t.Fatalf("IPv4 default ROA = %s, want Valid", got)
	}
	if got := table.Validate(mustPrefix(t, "203.0.113.0/24"), 64501); got != Invalid {
		t.Fatalf("IPv4 default ROA wrong origin = %s, want Invalid", got)
	}

	mustAdd(t, table, "::/0", 128, 0)
	if got := table.Validate(mustPrefix(t, "2001:db8::/32"), 64500); got != Invalid {
		t.Fatalf("IPv6 AS0 default route = %s, want Invalid", got)
	}
}
