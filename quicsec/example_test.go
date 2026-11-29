package quicsec_test

import (
	"errors"
	"fmt"
	"net/netip"
	"time"

	"formal.local/w30-66e1aca837/quicsec"
)

// ExampleParseLongHeader shows strict Initial packet validation including
// the 1200-byte floor.
func ExampleParseLongHeader() {
	dg := make([]byte, quicsec.MinInitialDatagram)
	dg[0] = 0xc0 // long form, fixed bit, Initial
	dg[1], dg[2], dg[3], dg[4] = 0, 0, 0, 1
	// DCID len 0, SCID len 0, token len 0, length 4, 4-byte packet number
	copy(dg[5:], []byte{0, 0, 0, 4, 0, 0, 0, 0})
	dg[9] = 0x03 // first payload byte encodes a 4-byte packet number

	h, err := quicsec.ParseLongHeader(dg)
	if err != nil {
		fmt.Println("error:", err)
		return
	}
	fmt.Println(h.IsInitial(), h.Version, len(h.PacketNumber))
	// Output: true 1 4
}

// ExampleTokenIssuer shows minting and verifying an address-validation
// token bound to client IP and ODCID.
func ExampleTokenIssuer() {
	issuer, err := quicsec.NewTokenIssuer(make([]byte, 32), 10*time.Second)
	if err != nil {
		panic(err)
	}
	client := netip.MustParseAddr("203.0.113.10")
	odcid := []byte{1, 2, 3, 4}

	token, err := issuer.Mint(client, odcid)
	if err != nil {
		panic(err)
	}
	fmt.Println("verify:", issuer.Verify(token, client, odcid) == nil)

	attacker := netip.MustParseAddr("198.51.100.66")
	err = issuer.Verify(token, attacker, odcid)
	fmt.Println("replay blocked:", errors.Is(err, quicsec.ErrTokenBinding))
	// Output:
	// verify: true
	// replay blocked: true
}

// ExampleLimiter shows the hard 3x anti-amplification budget.
func ExampleLimiter() {
	l := quicsec.NewLimiter()
	l.ObserveIncoming(400) // 400 bytes in

	fmt.Println("1200 out:", l.Reserve(1200) == nil)
	err := l.Reserve(1) // would exceed 3x
	fmt.Println("1201 blocked:", errors.Is(err, quicsec.ErrAmplificationLimit))
	// Output:
	// 1200 out: true
	// 1201 blocked: true
}

// ExampleVersionPolicy shows RFC 9368 downgrade protection against a forged
// Version Negotiation packet.
func ExampleVersionPolicy() {
	policy := quicsec.DefaultVersionPolicy()
	vi := &quicsec.VersionInformation{
		Chosen: quicsec.Version1,
		Others: []uint32{quicsec.Version2},
	}
	vn, err := quicsec.ParseVersionNegotiation([]byte{
		0x80, 0, 0, 0, 0, // flags + zero version
		1, 0x11, // DCID
		1, 0x22, // SCID
		0x6b, 0x33, 0x43, 0xcf, // v2
		0xff, 0x00, 0x00, 0x1d, // draft-29 (rollback attempt)
	})
	if err != nil {
		panic(err)
	}
	err = policy.ValidateNegotiation(vn, vi, 0xff00001d)
	fmt.Println("draft rollback blocked:", errors.Is(err, quicsec.ErrVersionDowngrade))
	// Output: draft rollback blocked: true
}
