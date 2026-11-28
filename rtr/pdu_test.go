package rtr

import (
	"bytes"
	"encoding/hex"
	"errors"
	"io"
	"net/netip"
	"reflect"
	"testing"
)

func pfx(t *testing.T, s string) netip.Prefix {
	t.Helper()
	p, err := netip.ParsePrefix(s)
	if err != nil {
		t.Fatalf("ParsePrefix(%q): %v", s, err)
	}
	return p
}

func mustIPv4(t *testing.T, announce bool, prefix string, maxLength uint8, asn uint32) PDU {
	t.Helper()
	pdu, err := NewIPv4Prefix(announce, pfx(t, prefix), maxLength, asn)
	if err != nil {
		t.Fatalf("constructor: %v", err)
	}
	return pdu
}

func mustIPv6(t *testing.T, announce bool, prefix string, maxLength uint8, asn uint32) PDU {
	t.Helper()
	pdu, err := NewIPv6Prefix(announce, pfx(t, prefix), maxLength, asn)
	if err != nil {
		t.Fatalf("constructor: %v", err)
	}
	return pdu
}

func mustASPA(t *testing.T, announce bool, customer uint32, providers ...uint32) PDU {
	t.Helper()
	pdu, err := NewASPA(announce, customer, providers...)
	if err != nil {
		t.Fatalf("ASPA constructor: %v", err)
	}
	return pdu
}

func TestPDUWireEncoding(t *testing.T) {
	tests := []struct {
		name string
		pdu  PDU
		hex  string
	}{
		{
			name: "SerialQuery",
			pdu:  NewSerialQuery(0x1234, 42),
			hex:  "010112340000000c0000002a",
		},
		{
			name: "ResetQuery",
			pdu:  NewResetQuery(),
			hex:  "0102000000000008",
		},
		{
			name: "CacheResponse",
			pdu:  NewCacheResponse(0x0102),
			hex:  "0103010200000008",
		},
		{
			name: "IPv4Announce",
			pdu:  mustIPv4(t, true, "192.0.2.0/24", 24, 64500),
			hex:  "010400000000001401181800c00002000000fbf4",
		},
		{
			name: "IPv4Withdraw",
			pdu:  mustIPv4(t, false, "192.0.2.0/24", 24, 64500),
			hex:  "010400000000001400181800c00002000000fbf4",
		},
		{
			name: "EndOfData",
			pdu:  NewEndOfData(1, 7),
			hex:  "010700010000000c00000007",
		},
		{
			name: "CacheReset",
			pdu:  NewCacheReset(),
			hex:  "0108000000000008",
		},
		{
			name: "ASPA",
			pdu:  mustASPA(t, true, 64500, 64501, 64502),
			hex:  "010b0100000000140000fbf40000fbf50000fbf6",
		},
		{
			name: "ErrorReport",
			pdu:  NewErrorReport(CodeCorruptData, []byte{1, 2, 3}, "bad"),
			hex:  "010a00000000001200000003010203626164",
		},
	}

	for _, tc := range tests {
		t.Run(tc.name, func(t *testing.T) {
			got, err := tc.pdu.Encode()
			if err != nil {
				t.Fatalf("Encode: %v", err)
			}
			if hex.EncodeToString(got) != tc.hex {
				t.Fatalf("wire = %s, want %s", hex.EncodeToString(got), tc.hex)
			}
			decoded, err := DecodePDU(got)
			if err != nil {
				t.Fatalf("Decode: %v", err)
			}
			if !reflect.DeepEqual(*decoded, tc.pdu) {
				t.Fatalf("round trip = %#v, want %#v", *decoded, tc.pdu)
			}
		})
	}
}

func TestIPv6RoundTripAndStreamDecoding(t *testing.T) {
	v6 := mustIPv6(t, true, "2001:db8::/32", 48, 64500)
	v4 := mustIPv4(t, true, "198.51.100.0/24", 24, 64501)
	a := mustASPA(t, true, 64500, 64501)
	end := NewEndOfData(9, 100)

	var stream []byte
	for _, pdu := range []PDU{v6, v4, a, end} {
		wire, err := pdu.Encode()
		if err != nil {
			t.Fatal(err)
		}
		stream = append(stream, wire...)
	}

	all, err := DecodeAll(stream)
	if err != nil {
		t.Fatalf("DecodeAll: %v", err)
	}
	if len(all) != 4 {
		t.Fatalf("DecodeAll returned %d PDUs, want 4", len(all))
	}
	if !reflect.DeepEqual(all[0], v6) || !reflect.DeepEqual(all[1], v4) ||
		!reflect.DeepEqual(all[2], a) || !reflect.DeepEqual(all[3], end) {
		t.Fatalf("DecodeAll result mismatch: %#v", all)
	}

	reader := bytes.NewReader(stream)
	for i := 0; i < 4; i++ {
		pdu, err := ReadPDU(reader)
		if err != nil {
			t.Fatalf("ReadPDU[%d]: %v", i, err)
		}
		if !reflect.DeepEqual(*pdu, all[i]) {
			t.Fatalf("ReadPDU[%d] = %#v, want %#v", i, *pdu, all[i])
		}
	}
}

func TestPDUDecodeErrors(t *testing.T) {
	valid := NewSerialQuery(1, 1)
	wire, _ := valid.Encode()

	if _, err := DecodePDU(wire[:4]); !errors.Is(err, ErrCorruptData) {
		t.Fatalf("short header error = %v, want CorruptData", err)
	}

	badLength := append([]byte(nil), wire...)
	badLength[7]++
	if _, err := DecodePDU(badLength); !errors.Is(err, ErrCorruptData) {
		t.Fatalf("length mismatch error = %v, want CorruptData", err)
	}

	badVersion := append([]byte(nil), wire...)
	badVersion[0] = 9
	if _, err := DecodePDU(badVersion); !errors.Is(err, ErrUnsupportedProtocolVersion) {
		t.Fatalf("version error = %v, want UnsupportedProtocolVersion", err)
	}

	badType := append([]byte(nil), wire...)
	badType[1] = 99
	if _, err := DecodePDU(badType); !errors.Is(err, ErrUnsupportedPDUType) {
		t.Fatalf("type error = %v, want UnsupportedPDUType", err)
	}

	v4 := mustIPv4(t, true, "192.0.2.0/24", 24, 64500)
	v4wire, _ := v4.Encode()
	badMax := append([]byte(nil), v4wire...)
	badMax[10] = 8
	if _, err := DecodePDU(badMax); !errors.Is(err, ErrCorruptData) {
		t.Fatalf("maxLength error = %v, want CorruptData", err)
	}

	errPDU := NewErrorReport(CodeCorruptData, []byte{1}, "x")
	errWire, _ := errPDU.Encode()
	errWire[11] = 100
	if _, err := DecodePDU(errWire); !errors.Is(err, ErrCorruptData) {
		t.Fatalf("ErrorReport length error = %v, want CorruptData", err)
	}

	aspa := mustASPA(t, true, 64500, 64501)
	aspaWire, _ := aspa.Encode()
	aspaWire[7] = 13
	aspaWire = aspaWire[:13]
	if _, err := DecodePDU(aspaWire); !errors.Is(err, ErrCorruptData) {
		t.Fatalf("ASPA length error = %v, want CorruptData", err)
	}

	if _, _, err := DecodeFirst(wire[:8]); !errors.Is(err, io.ErrUnexpectedEOF) {
		t.Fatalf("truncated stream error = %v, want io.ErrUnexpectedEOF", err)
	}
}

func TestPDUConstructorValidation(t *testing.T) {
	if _, err := NewIPv4Prefix(true, pfx(t, "2001:db8::/32"), 48, 1); err == nil {
		t.Fatal("IPv4 constructor accepted IPv6 prefix")
	}
	if _, err := NewIPv6Prefix(true, pfx(t, "192.0.2.0/24"), 24, 1); err == nil {
		t.Fatal("IPv6 constructor accepted IPv4 prefix")
	}
	if _, err := NewIPv4Prefix(true, pfx(t, "192.0.2.0/24"), 20, 1); err == nil {
		t.Fatal("prefix constructor accepted maxLength below prefix length")
	}
	if _, err := NewASPA(true, 0, 1); err == nil {
		t.Fatal("ASPA constructor accepted zero customer")
	}
}

func TestDecodeLegacyASPAProviderCountLayout(t *testing.T) {
	// Version 2, type 11, zero header field, length 20, flags=announce,
	// zero byte, provider count=1, customer AS64500, provider AS64501.
	wire, err := hex.DecodeString("020b000000000014010000010000fbf40000fbf5")
	if err != nil {
		t.Fatal(err)
	}
	pdu, err := DecodePDU(wire)
	if err != nil {
		t.Fatalf("DecodePDU: %v", err)
	}
	if pdu.ASPA == nil || !pdu.ASPA.Announce || pdu.ASPA.Customer != 64500 ||
		len(pdu.ASPA.Providers) != 1 || pdu.ASPA.Providers[0] != 64501 {
		t.Fatalf("legacy ASPA decode = %#v", pdu.ASPA)
	}
}
