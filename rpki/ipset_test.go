package rpki

import (
	"encoding/asn1"
	"net"
	"testing"
)

func TestIPSetPrefixContainment(t *testing.T) {
	parent := NewIPSet(AFIIPv4)
	child := NewIPSet(AFIIPv4)
	outside := NewIPSet(AFIIPv4)
	if err := parent.AddPrefix(net.ParseIP("10.0.0.0").To4(), 8); err != nil {
		t.Fatal(err)
	}
	if err := child.AddPrefix(net.ParseIP("10.10.0.0").To4(), 16); err != nil {
		t.Fatal(err)
	}
	if err := outside.AddPrefix(net.ParseIP("192.0.2.0").To4(), 24); err != nil {
		t.Fatal(err)
	}

	if !child.SubsetOf(parent) {
		t.Fatal("10.10/16 must be contained in 10/8")
	}
	if outside.SubsetOf(parent) {
		t.Fatal("192.0.2/24 must not be contained in 10/8")
	}
	if parent.Empty() {
		t.Fatal("set should not be empty")
	}
	if NewIPSet(AFIIPv4).Empty() == false {
		t.Fatal("fresh set should be empty")
	}
	if got := len(parent.Ranges()); got != 1 {
		t.Fatalf("expected 1 normalized range, got %d", got)
	}
	if !parent.Equal(parent) {
		t.Fatal("set should equal itself")
	}
	if child.Equal(parent) {
		t.Fatal("different sets must not be equal")
	}
	if NewIPSet(AFIIPv6).SubsetOf(parent) {
		t.Fatal("cross-family containment must be false")
	}
	if NewIPSet(99) != nil {
		t.Fatal("unknown AFI must yield nil set")
	}
}

func TestIPSetRangeAndMerge(t *testing.T) {
	set := NewIPSet(AFIIPv4)
	if err := set.AddRange(net.ParseIP("10.0.0.1").To4(), net.ParseIP("10.0.0.5").To4()); err != nil {
		t.Fatal(err)
	}
	if err := set.AddRange(net.ParseIP("10.0.0.6").To4(), net.ParseIP("10.0.0.10").To4()); err != nil {
		t.Fatal(err)
	}
	if got := len(set.Ranges()); got != 1 {
		t.Fatalf("adjacent ranges should merge, got %d", got)
	}
	if err := set.AddRange(net.ParseIP("10.0.0.20").To4(), net.ParseIP("10.0.0.10").To4()); err == nil {
		t.Fatal("inverted range must be rejected")
	}
}

func TestIPSetRejectsOversizedPrefix(t *testing.T) {
	set := NewIPSet(AFIIPv4)
	if err := set.AddPrefix([]byte{1, 2, 3, 4, 5}, 24); err == nil {
		t.Fatal("oversized address body must be rejected")
	}
	if err := set.AddPrefix(net.ParseIP("10.0.0.0").To4(), 33); err == nil {
		t.Fatal("prefix above family maximum must be rejected")
	}
}

func TestParseIPAddrBlocksInherit(t *testing.T) {
	// SEQUENCE { AFI 0x0001, IPAddressChoice [1] NULL (inherit) }.
	inherit := asn1.RawValue{Class: 2, Tag: 1, Bytes: nil}
	fam := ipAddrFamily{AddressFamily: []byte{0x00, 0x01}, IPAddressChoice: inherit}
	der, err := asn1.Marshal([]ipAddrFamily{fam})
	if err != nil {
		t.Fatal(err)
	}
	blocks, err := ParseIPAddrBlocks(der)
	if err != nil {
		t.Fatalf("parse inherit: %v", err)
	}
	set := blocks[AFIIPv4]
	if set == nil || set.Empty() {
		t.Fatal("inherit must populate the full family range")
	}
	full := NewIPSet(AFIIPv4)
	if err := full.AddPrefix(net.ParseIP("0.0.0.0").To4(), 0); err != nil {
		t.Fatal(err)
	}
	if !set.Equal(full) {
		t.Fatal("inherit should equal the 0.0.0.0/0 universe")
	}
}

func TestParseIPAddrBlocksRange(t *testing.T) {
	// Hand-build: family { AFI, [0] { [1] { SEQUENCE { min, max } } } }.
	minBS := asn1.BitString{Bytes: net.ParseIP("10.0.0.5").To4(), BitLength: 32}
	maxBS := asn1.BitString{Bytes: net.ParseIP("10.0.0.20").To4(), BitLength: 32}
	seqDER, err := asn1.Marshal(ipAddressRange{Min: minBS, Max: maxBS})
	if err != nil {
		t.Fatal(err)
	}
	var seqRaw asn1.RawValue
	if _, err := asn1.Unmarshal(seqDER, &seqRaw); err != nil {
		t.Fatal(err)
	}
	entryDER, err := asn1.Marshal(asn1.RawValue{
		Class: 2, Tag: 1, IsCompound: true, Bytes: seqRaw.FullBytes,
	})
	if err != nil {
		t.Fatal(err)
	}
	var entry asn1.RawValue
	if _, err := asn1.Unmarshal(entryDER, &entry); err != nil {
		t.Fatal(err)
	}
	fam := ipAddrFamily{
		AddressFamily: []byte{0x00, 0x01},
		IPAddressChoice: asn1.RawValue{
			Class: 2, Tag: 0, IsCompound: true, Bytes: entry.FullBytes,
		},
	}
	der, err := asn1.Marshal([]ipAddrFamily{fam})
	blocks, err := ParseIPAddrBlocks(der)
	if err != nil {
		t.Fatalf("parse range: %v", err)
	}
	target := NewIPSet(AFIIPv4)
	if err := target.AddPrefix(net.ParseIP("10.0.0.0").To4(), 24); err != nil {
		t.Fatal(err)
	}
	if !blocks[AFIIPv4].SubsetOf(target) {
		t.Fatal("10.0.0.5..10.0.0.20 must be contained in 10.0.0.0/24")
	}
}

func TestParseIPAddrBlocksRejectsBadAFI(t *testing.T) {
	fam := ipAddrFamily{
		AddressFamily:   []byte{0x00, 0x09},
		IPAddressChoice: asn1.RawValue{Class: 2, Tag: 1},
	}
	der, _ := asn1.Marshal([]ipAddrFamily{fam})
	if _, err := ParseIPAddrBlocks(der); err == nil {
		t.Fatal("unknown AFI must be rejected")
	}
}

func TestCheckBitStringCanonical(t *testing.T) {
	if err := checkBitStringCanonical(asn1.BitString{Bytes: []byte{0xF0}, BitLength: 4}); err != nil {
		t.Fatalf("valid bit string rejected: %v", err)
	}
	if err := checkBitStringCanonical(asn1.BitString{Bytes: []byte{0x0F}, BitLength: 12}); err == nil {
		t.Fatal("length/body mismatch must be rejected")
	}
	if err := checkBitStringCanonical(asn1.BitString{Bytes: []byte{0x03}, BitLength: 1}); err == nil {
		t.Fatal("non-zero unused trailing bit must be rejected")
	}
	if err := checkBitStringCanonical(asn1.BitString{BitLength: -1}); err == nil {
		t.Fatal("negative bit length must be rejected")
	}
}
