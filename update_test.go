package bgp

import (
	"bytes"
	"encoding/binary"
	"net/netip"
	"reflect"
	"testing"
)

func mustPrefix(t *testing.T, value string) netip.Prefix {
	t.Helper()
	prefix, err := netip.ParsePrefix(value)
	if err != nil {
		t.Fatalf("ParsePrefix(%q): %v", value, err)
	}
	return prefix
}

func pathAttribute(flags AttributeFlags, typeCode uint8, value []byte) PathAttribute {
	return PathAttribute{Flags: flags, TypeCode: typeCode, Value: append([]byte(nil), value...)}
}

func TestUpdateRoundTrip(t *testing.T) {
	asPath, err := EncodeASPath(ASPath{
		{Type: ASSequence, ASNs: []uint32{65000, 65001, 65002}},
	}, false)
	if err != nil {
		t.Fatal(err)
	}
	largeValue := bytes.Repeat([]byte{0xa5}, 300)
	original := &Update{
		WithdrawnRoutes: []NLRI{
			{Prefix: mustPrefix(t, "10.0.0.0/8")},
			{Prefix: mustPrefix(t, "192.0.2.0/24")},
		},
		PathAttributes: []PathAttribute{
			pathAttribute(AttrTransitive, AttrOrigin, []byte{0}),
			pathAttribute(AttrTransitive, AttrASPath, asPath),
			pathAttribute(AttrTransitive, AttrNextHop, []byte{192, 0, 2, 1}),
			pathAttribute(AttrOptional|AttrTransitive|AttrPartial|AttrExtendedLength, 99, largeValue),
			pathAttribute(AttrOptional|AttrTransitive|AttrExtendedLength, 100, []byte{1, 2}),
		},
		NLRI: []NLRI{
			{Prefix: mustPrefix(t, "203.0.113.0/24")},
			{Prefix: mustPrefix(t, "0.0.0.0/0")},
			{Prefix: mustPrefix(t, "198.51.100.128/25")},
		},
	}

	encoded, err := original.MarshalBinary()
	if err != nil {
		t.Fatalf("MarshalBinary: %v", err)
	}
	var decoded Update
	if err := decoded.UnmarshalBinary(encoded); err != nil {
		t.Fatalf("UnmarshalBinary: %v", err)
	}
	if !reflect.DeepEqual(original, &decoded) {
		t.Fatalf("round trip mismatch\nwant: %#v\ngot:  %#v", original, &decoded)
	}
}

func TestUpdateAddPathRoundTripAndWireIDs(t *testing.T) {
	prefix := mustPrefix(t, "10.0.0.0/8")
	original := &Update{
		WithdrawnRoutes: []NLRI{
			{Prefix: prefix, PathID: 1},
			{Prefix: prefix, PathID: 2},
		},
		PathAttributes: []PathAttribute{
			pathAttribute(AttrTransitive, AttrOrigin, []byte{0}),
		},
		NLRI: []NLRI{
			{Prefix: prefix, PathID: 7},
			{Prefix: prefix, PathID: 9},
			{Prefix: mustPrefix(t, "192.0.2.0/24"), PathID: 0x11223344},
		},
	}
	opts := AddPathBoth(true)
	encoded, err := original.MarshalBinaryWithOptions(opts)
	if err != nil {
		t.Fatalf("MarshalBinaryWithOptions: %v", err)
	}

	if got := int(binary.BigEndian.Uint16(encoded[:2])); got != 12 {
		t.Fatalf("withdrawn length = %d, want 12", got)
	}
	if got := binary.BigEndian.Uint32(encoded[2:6]); got != 1 {
		t.Fatalf("first withdrawn PathID = %d, want 1", got)
	}
	if got := binary.BigEndian.Uint32(encoded[8:12]); got != 2 {
		t.Fatalf("second withdrawn PathID = %d, want 2", got)
	}

	var decoded Update
	if err := decoded.UnmarshalBinaryWithOptions(encoded, opts); err != nil {
		t.Fatalf("UnmarshalBinaryWithOptions: %v", err)
	}
	if !reflect.DeepEqual(original, &decoded) {
		t.Fatalf("round trip mismatch\nwant: %#v\ngot:  %#v", original, &decoded)
	}
}

func TestUpdateAddPathIndependentDirections(t *testing.T) {
	prefix := mustPrefix(t, "203.0.113.0/24")
	original := &Update{
		WithdrawnRoutes: []NLRI{{Prefix: prefix, PathID: 42}},
		NLRI:            []NLRI{{Prefix: prefix}},
	}
	opts := AddPathConfig{Withdrawn: true, NLRI: false}
	encoded, err := original.MarshalBinaryWithOptions(opts)
	if err != nil {
		t.Fatalf("MarshalBinaryWithOptions: %v", err)
	}
	var decoded Update
	if err := decoded.UnmarshalBinaryWithOptions(encoded, opts); err != nil {
		t.Fatalf("UnmarshalBinaryWithOptions: %v", err)
	}
	if !reflect.DeepEqual(original, &decoded) {
		t.Fatalf("round trip mismatch\nwant: %#v\ngot:  %#v", original, &decoded)
	}
}

func TestAddPathPathIDRequiresNegotiation(t *testing.T) {
	u := &Update{NLRI: []NLRI{{Prefix: mustPrefix(t, "10.0.0.0/8"), PathID: 3}}}
	if _, err := u.MarshalBinary(); err == nil {
		t.Fatal("expected error for non-zero PathID without ADD-PATH")
	}
}

func TestExtendedLengthIsGeneratedAndPreserved(t *testing.T) {
	value := bytes.Repeat([]byte{0x5a}, 256)
	u := &Update{
		PathAttributes: []PathAttribute{
			pathAttribute(AttrTransitive, 200, value),
		},
	}
	encoded, err := u.MarshalBinary()
	if err != nil {
		t.Fatalf("MarshalBinary: %v", err)
	}
	// withdrawn length (2) + attrs length (2) + flags/type (2).
	flags := AttributeFlags(encoded[4])
	if !flags.ExtendedLength() {
		t.Fatalf("extended-length bit not generated: flags=0x%02x", byte(flags))
	}
	if got := binary.BigEndian.Uint16(encoded[6:8]); got != 256 {
		t.Fatalf("extended length = %d, want 256", got)
	}

	var decoded Update
	if err := decoded.UnmarshalBinary(encoded); err != nil {
		t.Fatalf("UnmarshalBinary: %v", err)
	}
	if !decoded.PathAttributes[0].Flags.ExtendedLength() {
		t.Fatal("decoded attribute lost extended-length flag")
	}
	if !bytes.Equal(decoded.PathAttributes[0].Value, value) {
		t.Fatal("decoded extended-length value changed")
	}
}

func TestMalformedUpdatesRejected(t *testing.T) {
	tests := []struct {
		name string
		data []byte
		opts AddPathConfig
	}{
		{name: "short withdrawn length", data: []byte{0x00, 0x05}},
		{name: "short attributes length", data: []byte{0, 0, 0}},
		{name: "attributes length beyond body", data: []byte{0, 0, 0, 3, 0x40}},
		{name: "attribute value beyond body", data: []byte{0, 0, 0, 4, 0x40, 1, 3}},
		{name: "truncated extended header", data: []byte{0, 0, 0, 3, 0x50, 99, 0}},
		{name: "extended value beyond body", data: []byte{0, 0, 0, 6, 0x50, 99, 0, 200, 0, 0}},
		{name: "reserved flag bit", data: []byte{0, 0, 0, 3, 0x01, 1, 0}},
		{name: "type zero", data: []byte{0, 0, 0, 3, 0x40, 0, 0}},
		{name: "prefix length 33", data: []byte{0, 0, 0, 0, 33}},
		{name: "truncated prefix bytes", data: []byte{0, 0, 0, 0, 24, 10, 0}},
		{name: "non-zero unused prefix bits", data: []byte{0, 0, 0, 0, 9, 10, 0x81}},
		{
			name: "truncated add-path ID",
			data: []byte{0, 4, 1, 2, 3, 4, 0, 0},
			opts: AddPathConfig{Withdrawn: true},
		},
	}
	for _, test := range tests {
		t.Run(test.name, func(t *testing.T) {
			var u Update
			if err := u.UnmarshalBinaryWithOptions(test.data, test.opts); err == nil {
				t.Fatal("expected malformed UPDATE to be rejected")
			}
			if u.WithdrawnRoutes != nil || u.PathAttributes != nil || u.NLRI != nil {
				t.Fatal("receiver changed after a failed decode")
			}
		})
	}
}

func TestUpdateMessageRoundTrip(t *testing.T) {
	u := &Update{NLRI: []NLRI{{Prefix: mustPrefix(t, "203.0.113.0/24")}}}
	message, err := u.MarshalMessage(AddPathConfig{})
	if err != nil {
		t.Fatalf("MarshalMessage: %v", err)
	}
	if len(message) < BGPHeaderLength || message[18] != BGPUpdateType {
		t.Fatalf("not a BGP UPDATE message: %x", message)
	}
	var decoded Update
	if err := decoded.UnmarshalMessage(message, AddPathConfig{}); err != nil {
		t.Fatalf("UnmarshalMessage: %v", err)
	}
	if !reflect.DeepEqual(u, &decoded) {
		t.Fatalf("message round trip mismatch\nwant: %#v\ngot:  %#v", u, &decoded)
	}
}
