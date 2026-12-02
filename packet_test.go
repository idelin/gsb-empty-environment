package vrrp

import (
	"bytes"
	"errors"
	"net"
	"testing"
	"time"
)

func TestPacketIPv4RoundTrip(t *testing.T) {
	vips := []net.IP{
		net.ParseIP("10.0.0.1").To4(),
		net.ParseIP("10.0.0.2").To4(),
		net.ParseIP("10.0.0.3").To4(),
	}
	p, err := NewAdvertisement(42, 150, 250*time.Millisecond, vips...)
	if err != nil {
		t.Fatalf("NewAdvertisement: %v", err)
	}
	raw, err := p.MarshalIPv4()
	if err != nil {
		t.Fatalf("MarshalIPv4: %v", err)
	}
	if got, want := len(raw), 8+4*len(vips); got != want {
		t.Fatalf("packet length = %d, want %d", got, want)
	}
	if raw[0] != 0x31 {
		t.Fatalf("version/type byte = %#02x, want 0x31", raw[0])
	}
	if raw[1] != 42 || raw[2] != 150 || raw[3] != uint8(len(vips)) {
		t.Fatalf("header fields = %#02x %#02x %#02x", raw[1], raw[2], raw[3])
	}
	if got := int(raw[4])<<8 | int(raw[5]); got != 25 {
		t.Fatalf("interval field = %d, want 25 centiseconds", got)
	}
	if p.Checksum == 0 {
		t.Fatal("checksum was not populated")
	}

	got, err := ParseIPv4(raw)
	if err != nil {
		t.Fatalf("ParseIPv4: %v", err)
	}
	if got.Version != Version || got.Type != TypeAdvertisement || got.VRID != 42 {
		t.Fatalf("unexpected header: %+v", got)
	}
	if got.Priority != 150 || got.MaxAdverInt != 25 {
		t.Fatalf("unexpected fields: priority=%d interval=%d", got.Priority, got.MaxAdverInt)
	}
	if got.Checksum != p.Checksum {
		t.Fatalf("checksum = %#04x, want %#04x", got.Checksum, p.Checksum)
	}
	for i := range vips {
		if !bytes.Equal(got.VirtualIPs[i], vips[i]) {
			t.Fatalf("address %d = %s, want %s", i, got.VirtualIPs[i], vips[i])
		}
	}
}

func TestIPv4ChecksumDetectsCorruption(t *testing.T) {
	p, err := NewAdvertisement(9, 100, time.Second, net.ParseIP("192.0.2.1").To4())
	if err != nil {
		t.Fatal(err)
	}
	raw, err := p.MarshalIPv4()
	if err != nil {
		t.Fatal(err)
	}
	raw[2] ^= 0x01
	if _, err := ParseIPv4(raw); !errors.Is(err, ErrChecksum) {
		t.Fatalf("ParseIPv4 error = %v, want ErrChecksum", err)
	}
}

func TestIPv6PseudoHeaderChecksumVector(t *testing.T) {
	src := net.ParseIP("2001:db8::1")
	dst := net.ParseIP("ff02::12")
	vips := []net.IP{
		net.ParseIP("2001:db8::2"),
		net.ParseIP("2001:db8::3"),
	}
	p, err := NewAdvertisement(2, 254, time.Second, vips...)
	if err != nil {
		t.Fatal(err)
	}
	raw, err := p.MarshalIPv6(src, dst)
	if err != nil {
		t.Fatal(err)
	}
	if got, want := len(raw), 8+16*len(vips); got != want {
		t.Fatalf("packet length = %d, want %d", got, want)
	}
	// Independently calculated RFC 9568 / RFC 8200 pseudo-header vector.
	if got, want := binaryUint16(raw[6:8]), uint16(0x47b8); got != want {
		t.Fatalf("IPv6 checksum = %#04x, want %#04x", got, want)
	}
	if p.Checksum != 0x47b8 {
		t.Fatalf("Packet.Checksum = %#04x, want 0x47b8", p.Checksum)
	}

	got, err := ParseIPv6(raw, src, dst)
	if err != nil {
		t.Fatalf("ParseIPv6: %v", err)
	}
	if got.Priority != 254 || got.MaxAdverInt != 100 || len(got.VirtualIPs) != 2 {
		t.Fatalf("unexpected parsed packet: %+v", got)
	}

	raw[len(raw)-1] ^= 0x01
	if _, err := ParseIPv6(raw, src, dst); !errors.Is(err, ErrChecksum) {
		t.Fatalf("corrupted packet error = %v, want ErrChecksum", err)
	}
}

func TestIPv6ChecksumIsPseudoHeaderSensitive(t *testing.T) {
	vips := []net.IP{net.ParseIP("2001:db8::100")}
	p, err := NewAdvertisement(1, 100, 100*time.Millisecond, vips...)
	if err != nil {
		t.Fatal(err)
	}
	src := net.ParseIP("fe80::1")
	dst := net.ParseIP("ff02::1:ff00:64")
	a, err := p.MarshalIPv6(src, dst)
	if err != nil {
		t.Fatal(err)
	}
	otherSrc := net.ParseIP("fe80::2")
	b, err := p.MarshalIPv6(otherSrc, dst)
	if err != nil {
		t.Fatal(err)
	}
	if got, want := binaryUint16(a[6:8]), binaryUint16(b[6:8]); got == want {
		t.Fatalf("checksum %#04x did not change with pseudo-header source", got)
	}
	if _, err := ParseIPv6(a, otherSrc, dst); !errors.Is(err, ErrChecksum) {
		t.Fatalf("wrong-source parse error = %v, want ErrChecksum", err)
	}
}

func TestPacketValidation(t *testing.T) {
	v4 := net.ParseIP("10.0.0.1").To4()
	v6 := net.ParseIP("2001:db8::1")

	if _, err := NewAdvertisement(0, 100, time.Second, v4); !errors.Is(err, ErrInvalidConfig) {
		t.Fatalf("VRID 0 error = %v", err)
	}
	if _, err := NewAdvertisement(1, 100, 251*time.Millisecond, v4); !errors.Is(err, ErrInvalidConfig) {
		t.Fatalf("non-centisecond interval error = %v", err)
	}
	if _, err := NewAdvertisement(1, 100, 0, v4); !errors.Is(err, ErrInvalidConfig) {
		t.Fatalf("zero interval error = %v", err)
	}
	if _, err := NewAdvertisement(1, 100, 4096*Centisecond, v4); !errors.Is(err, ErrInvalidConfig) {
		t.Fatalf("oversized interval error = %v", err)
	}
	if _, err := NewAdvertisement(1, 100, time.Second, v4, v6); !errors.Is(err, ErrInvalidPacket) {
		t.Fatalf("mixed-family error = %v", err)
	}

	p, err := NewAdvertisement(1, 100, time.Second, v6)
	if err != nil {
		t.Fatal(err)
	}
	if _, err := p.MarshalIPv6(nil, net.ParseIP("ff02::1")); !errors.Is(err, ErrInvalidPacket) {
		t.Fatalf("missing IPv6 source error = %v", err)
	}
}

func TestParseRejectsMalformedMessages(t *testing.T) {
	p, err := NewAdvertisement(7, 100, time.Second, net.ParseIP("10.1.1.1").To4())
	if err != nil {
		t.Fatal(err)
	}
	good, err := p.MarshalIPv4()
	if err != nil {
		t.Fatal(err)
	}

	cases := []struct {
		name string
		data []byte
	}{
		{"short", good[:7]},
		{"extra", append(append([]byte(nil), good...), 0)},
		{"version", append([]byte(nil), good...)},
		{"count", append([]byte(nil), good...)},
		{"reserved interval", append([]byte(nil), good...)},
	}
	cases[2].data[0] = 0x21
	cases[3].data[3] = 0
	cases[4].data[4] = 0xf0

	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			if _, err := ParseIPv4(tc.data); err == nil {
				t.Fatal("ParseIPv4 accepted malformed packet")
			}
		})
	}
}

func binaryUint16(b []byte) uint16 {
	return uint16(b[0])<<8 | uint16(b[1])
}
