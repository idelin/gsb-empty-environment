package edhoc

import (
	"errors"
	"testing"
)

func TestDeterministicCBORRejectsNonCanonicalInput(t *testing.T) {
	cases := []struct {
		name string
		data []byte
	}{
		{name: "non-shortest zero", data: []byte{0x18, 0x00}},
		{name: "non-shortest uint16", data: []byte{0x19, 0x00, 0x18}},
		{name: "non-shortest negative", data: []byte{0x38, 0x00}},
		{name: "non-shortest bstr length", data: []byte{0x58, 0x01, 0xaa}},
		{name: "indefinite array", data: []byte{0x9f, 0x01, 0xff}},
		{name: "indefinite map", data: []byte{0xbf, 0x00, 0x01, 0xff}},
		{name: "indefinite bstr", data: []byte{0x7f, 0x41, 0xaa, 0xff}},
		{name: "trailing byte", data: []byte{0x01, 0x02}},
		{name: "map key order", data: []byte{0xa2, 0x18, 0x18, 0x01, 0x00, 0x02}},
		{name: "length-first instead of bytewise", data: []byte{0xa2, 0x20, 0x02, 0x18, 0x64, 0x01}},
		{name: "duplicate map key", data: []byte{0xa2, 0x00, 0x01, 0x00, 0x02}},
		{name: "tag encoding", data: []byte{0xc0, 0x01}},
	}
	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			if _, err := DecodeCBOR(tc.data); err == nil {
				t.Fatalf("non-canonical input accepted: %x", tc.data)
			} else if !errors.Is(err, ErrNonCanonicalCBOR) && !errors.Is(err, ErrMalformedCBOR) {
				t.Fatalf("unexpected error type: %v", err)
			}
		})
	}
}

func TestDeterministicCBORAcceptsCanonicalValues(t *testing.T) {
	data := []byte{0xa2, 0x00, 0x01, 0x18, 0x18, 0x02}
	v, err := DecodeCBOR(data)
	if err != nil {
		t.Fatal(err)
	}
	if v.Kind != CBORMap || len(v.Map) != 2 {
		t.Fatalf("unexpected decoded value: %#v", v)
	}
	again, err := EncodeCBOR(v)
	if err != nil {
		t.Fatal(err)
	}
	if string(again) != string(data) {
		t.Fatalf("canonical round trip mismatch: %x != %x", again, data)
	}

	// RFC 8949 bytewise ordering: key 100 (0x1864) sorts before key -1 (0x20)
	// even though the -1 encoding is shorter.
	bytewise := []byte{0xa2, 0x18, 0x64, 0x01, 0x20, 0x02}
	v2, err := DecodeCBOR(bytewise)
	if err != nil {
		t.Fatal(err)
	}
	again, err = EncodeCBOR(v2)
	if err != nil {
		t.Fatal(err)
	}
	if string(again) != string(bytewise) {
		t.Fatalf("bytewise map round trip mismatch: %x != %x", again, bytewise)
	}
}

func TestMessage1RejectsNonCanonicalIntegerInjection(t *testing.T) {
	initParty := newTestParty(t, 1, "initiator")
	respParty := newTestParty(t, 2, "responder")
	store := newStore(t, initParty.credential, respParty.credential)
	policy := policyFor(0)
	initiator, err := NewInitiator(InitiatorConfig{
		Policy: policy, Store: store, OwnCredentialID: initParty.credential.IDCred,
		CI: CIDInt(1), OfferedSuites: []int{0},
	})
	if err != nil {
		t.Fatal(err)
	}
	m1, err := initiator.Message1()
	if err != nil {
		t.Fatal(err)
	}
	if len(m1) == 0 || m1[0] != 0x00 {
		t.Fatalf("expected one-byte METHOD encoding, got %x", m1[:min(4, len(m1))])
	}
	bad := append([]byte{0x18, 0x00}, m1[1:]...)
	responder, err := NewResponder(ResponderConfig{
		Policy: policy, Store: store, OwnCredentialID: respParty.credential.IDCred,
		CR: CIDInt(2),
	})
	if err != nil {
		t.Fatal(err)
	}
	if _, err := responder.HandleMessage1(bad); err == nil || !errors.Is(err, ErrNonCanonicalCBOR) {
		t.Fatalf("expected non-canonical rejection, got %v", err)
	}
}
