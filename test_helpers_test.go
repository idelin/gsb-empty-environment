package pcepsec

import (
	"encoding/binary"
	"net/netip"
	"testing"
)

func testFrame(t *testing.T, messageType MessageType, objects ...[]byte) []byte {
	t.Helper()
	frame := []byte{0x20, byte(messageType), 0, 0}
	for _, object := range objects {
		frame = append(frame, object...)
	}
	binary.BigEndian.PutUint16(frame[2:4], uint16(len(frame)))
	return frame
}

func testObject(t *testing.T, class, objectType uint8, processing, ignore bool, body []byte) []byte {
	t.Helper()
	if len(body)%4 != 0 {
		t.Fatalf("test object body length %d is not a multiple of 4", len(body))
	}
	flags := objectType << 4
	if processing {
		flags |= 0x02
	}
	if ignore {
		flags |= 0x01
	}
	object := []byte{class, flags, 0, 0}
	object = append(object, body...)
	binary.BigEndian.PutUint16(object[2:4], uint16(len(object)))
	return object
}

func testOpenObject(t *testing.T, flags uint32) []byte {
	t.Helper()
	body := []byte{1, 0, 0, 0, 0, 16, 0, 4}
	body = append(body, make([]byte, 4)...)
	binary.BigEndian.PutUint32(body[8:12], flags)
	return testObject(t, ClassOpen, TypeDefault, true, false, body)
}

func testSRPObject(t *testing.T, id uint32) []byte {
	t.Helper()
	body := make([]byte, 8)
	binary.BigEndian.PutUint32(body[:4], id)
	return testObject(t, ClassSRP, TypeDefault, true, false, body)
}

func testLSPObject(t *testing.T, plspID uint32, delegate bool, symbolicName string) []byte {
	t.Helper()
	body := make([]byte, 4)
	word := plspID << 12
	if delegate {
		word |= uint32(LSPFlagDelegate)
	}
	binary.BigEndian.PutUint32(body[:4], word)
	if symbolicName != "" {
		body = appendTLVForTest(t, body, TLVSymbolicPathName, []byte(symbolicName))
	}
	return testObject(t, ClassLSP, TypeDefault, true, false, body)
}

func appendTLVForTest(t *testing.T, body []byte, tlvType uint16, value []byte) []byte {
	t.Helper()
	tlv := make([]byte, 4+len(value))
	binary.BigEndian.PutUint16(tlv[0:2], tlvType)
	binary.BigEndian.PutUint16(tlv[2:4], uint16(len(value)))
	copy(tlv[4:], value)
	if len(tlv)%4 != 0 {
		tlv = append(tlv, make([]byte, 4-len(tlv)%4)...)
	}
	return append(body, tlv...)
}

func testIPv4PrefixSubobject(t *testing.T, xBit bool, prefixText string) []byte {
	t.Helper()
	prefix, err := netip.ParsePrefix(prefixText)
	if err != nil {
		t.Fatal(err)
	}
	address := prefix.Addr().As4()
	first := uint8(1)
	if xBit {
		first |= 0x80
	}
	sub := []byte{first, 8}
	sub = append(sub, address[:]...)
	sub = append(sub, uint8(prefix.Bits()), 0)
	return sub
}

func testASNSubobject(t *testing.T, xBit bool, asn uint16) []byte {
	t.Helper()
	first := uint8(32)
	if xBit {
		first |= 0x80
	}
	sub := []byte{first, 4, 0, 0}
	binary.BigEndian.PutUint16(sub[2:4], asn)
	return sub
}

func testEROObject(t *testing.T, prefixes []string, asns []uint16) []byte {
	t.Helper()
	var body []byte
	for _, prefix := range prefixes {
		body = append(body, testIPv4PrefixSubobject(t, false, prefix)...)
	}
	for _, asn := range asns {
		sub := testASNSubobject(t, false, asn)
		sub[0] = 32
		body = append(body, sub...)
	}
	return testObject(t, ClassERO, TypeDefault, true, false, body)
}

func testXROObject(t *testing.T, failure bool, prefixes []string, asns []uint16) []byte {
	t.Helper()
	flags := uint16(0)
	if failure {
		flags = 0x0001
	}
	body := []byte{0, 0, 0, 0}
	binary.BigEndian.PutUint16(body[2:4], flags)
	for _, prefix := range prefixes {
		body = append(body, testIPv4PrefixSubobject(t, false, prefix)...)
	}
	for _, asn := range asns {
		body = append(body, testASNSubobject(t, false, asn)...)
	}
	return testObject(t, ClassXRO, TypeDefault, true, false, body)
}
