package bmp

import (
	"errors"
	"net"
	"testing"
)

func TestPeerHeaderIPv4FlagViews(t *testing.T) {
	cases := []struct {
		name  string
		flags PeerFlags
		view  ViewType
	}{
		{"pre-policy", 0, ViewPrePolicyIn},
		{"post-policy", PeerFlags(FlagL), ViewPostPolicyIn},
		{"adj-rib-out", PeerFlags(FlagO), ViewAdjRIBOut},
		{"legacy-as", PeerFlags(FlagA), ViewPrePolicyIn},
	}
	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			ph := testPeerHeader(PeerTypeGlobalInstance, tc.flags, 65000, "192.0.2.10")
			view, err := ph.View()
			if err != nil {
				t.Fatalf("unexpected error: %v", err)
			}
			if view != tc.view {
				t.Fatalf("view = %s, want %s", view, tc.view)
			}
			buf := make([]byte, PeerHeaderLen)
			if err := ph.encode(buf); err != nil {
				t.Fatalf("encode: %v", err)
			}
			decoded, err := decodePeerHeader(buf)
			if err != nil {
				t.Fatalf("decode: %v", err)
			}
			if !decoded.Address.Equal(ph.Address) || decoded.AS != ph.AS || decoded.Flags != ph.Flags {
				t.Fatalf("round trip mismatch: %+v vs %+v", decoded, ph)
			}
		})
	}
}

func TestPeerHeaderIPv6Flag(t *testing.T) {
	ph := testPeerHeader(PeerTypeGlobalInstance, PeerFlags(FlagV)|PeerFlags(FlagL), 65000, "2001:db8::1")
	view, err := ph.View()
	if err != nil || view != ViewPostPolicyIn {
		t.Fatalf("view = %v, err = %v", view, err)
	}
	buf := make([]byte, PeerHeaderLen)
	if err := ph.encode(buf); err != nil {
		t.Fatalf("encode: %v", err)
	}
	decoded, err := decodePeerHeader(buf)
	if err != nil {
		t.Fatalf("decode: %v", err)
	}
	if !decoded.Flags.IPv6() || !decoded.Address.Equal(ph.Address) {
		t.Fatalf("ipv6 round trip mismatch: %+v", decoded)
	}
	if decoded.Address.To4() != nil {
		t.Fatalf("expected 16-octet ipv6 address")
	}
}

func TestLocRIBFilteredFlag(t *testing.T) {
	ph := locRIBHeader(PeerFlags(FlagF))
	view, err := ph.View()
	if err != nil || view != ViewLocRIB {
		t.Fatalf("loc-rib view = %v, err = %v", view, err)
	}
	if !ph.Flags.Filtered() {
		t.Fatal("expected F flag to be set")
	}
	buf := make([]byte, PeerHeaderLen)
	if err := ph.encode(buf); err != nil {
		t.Fatalf("encode: %v", err)
	}
	if _, err := decodePeerHeader(buf); err != nil {
		t.Fatalf("loc-rib decode: %v", err)
	}
}

func TestInvalidFlagCombinations(t *testing.T) {
	invalid := []PeerHeader{
		testPeerHeader(PeerTypeGlobalInstance, PeerFlags(FlagO)|PeerFlags(FlagL), 1, "192.0.2.1"),
		testPeerHeader(PeerTypeGlobalInstance, PeerFlags(FlagF), 1, "192.0.2.1"),
		testPeerHeader(PeerTypeGlobalInstance, 0x01, 1, "192.0.2.1"),
		locRIBHeader(PeerFlags(FlagO)),
	}
	for i, ph := range invalid {
		buf := make([]byte, PeerHeaderLen)
		if err := ph.encode(buf); err != nil {
			t.Fatalf("case %d encode: %v", i, err)
		}
		if _, err := decodePeerHeader(buf); err == nil {
			t.Fatalf("case %d: expected rejection of flags %08b", i, ph.Flags)
		}
	}
}

func TestViewIsolationByKey(t *testing.T) {
	pre := testPeerHeader(PeerTypeGlobalInstance, 0, 65000, "192.0.2.1")
	post := testPeerHeader(PeerTypeGlobalInstance, PeerFlags(FlagL), 65000, "192.0.2.1")
	if pre.Key() != post.Key() {
		t.Fatal("same peer must produce same key regardless of view flags")
	}
	view1, _ := pre.View()
	view2, _ := post.View()
	if view1 == view2 {
		t.Fatal("views must differ")
	}
}

func TestMalformedCommonHeaders(t *testing.T) {
	if _, err := Decode(nil); !errors.Is(err, ErrTruncated) {
		t.Fatalf("nil: %v", err)
	}
	badVersion := []byte{4, 0, 0, 0, 6, 4}
	if _, err := Decode(badVersion); !errors.Is(err, ErrVersion) {
		t.Fatalf("version: %v", err)
	}
	badLength := []byte{3, 0, 0, 0, 5, 4}
	if _, err := Decode(badLength); !errors.Is(err, ErrLength) {
		t.Fatalf("length: %v", err)
	}
	badType := []byte{3, 0, 0, 0, 6, 99}
	if _, err := Decode(badType); !errors.Is(err, ErrUnknownMessageType) {
		t.Fatalf("type: %v", err)
	}
}

func TestTruncatedPeerHeaderRejected(t *testing.T) {
	ph := testPeerHeader(PeerTypeGlobalInstance, 0, 1, "192.0.2.1")
	buf := make([]byte, PeerHeaderLen)
	if err := ph.encode(buf); err != nil {
		t.Fatal(err)
	}
	if _, err := decodePeerHeader(buf[:PeerHeaderLen-1]); !errors.Is(err, ErrTruncated) {
		t.Fatalf("truncation: %v", err)
	}
}

func TestIPv4MappedInV0PrefixRejected(t *testing.T) {
	ph := testPeerHeader(PeerTypeGlobalInstance, 0, 1, "192.0.2.1")
	buf := make([]byte, PeerHeaderLen)
	if err := ph.encode(buf); err != nil {
		t.Fatal(err)
	}
	// Put non-zero padding in the IPv4 zone.
	buf[10] = 1
	if _, err := decodePeerHeader(buf); !errors.Is(err, ErrInvalidFlags) {
		t.Fatalf("padding: %v", err)
	}
}

func TestNetIPUsage(t *testing.T) {
	if net.IPv4zero.To4() == nil {
		t.Fatal("ipv4 zero setup failure")
	}
}
