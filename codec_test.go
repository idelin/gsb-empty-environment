package dhcpv6

import (
	"bytes"
	"errors"
	"net/netip"
	"testing"
)

func TestMessageOptionRoundTrip(t *testing.T) {
	address := IAAddress{
		Address:           netip.MustParseAddr("2001:db8:1::10"),
		PreferredLifetime: 600,
		ValidLifetime:     1200,
	}
	prefix := IAPrefix{
		Prefix:            netip.MustParsePrefix("2001:db8:100::/56"),
		PreferredLifetime: 600,
		ValidLifetime:     1200,
	}
	iana, err := EncodeIANA(IANA{IAID: 7, T1: 300, T2: 450, Addresses: []IAAddress{address}})
	if err != nil {
		t.Fatal(err)
	}
	iapd, err := EncodeIAPD(IAPD{IAID: 8, T1: 300, T2: 450, Prefixes: []IAPrefix{prefix}})
	if err != nil {
		t.Fatal(err)
	}
	message := &Message{
		Type:          MessageSolicit,
		TransactionID: 0x123456,
		Options: Options{
			NewClientIDOption([]byte{0, 1, 0, 1, 1, 2, 3, 4}),
			NewServerIDOption([]byte{0, 2, 0, 1, 5, 6, 7, 8}),
			iana,
			iapd,
			NewRapidCommitOption(),
		},
	}
	wire, err := message.MarshalBinary()
	if err != nil {
		t.Fatal(err)
	}
	decoded, err := ParseMessage(wire)
	if err != nil {
		t.Fatal(err)
	}
	if decoded.Type != message.Type || decoded.TransactionID != message.TransactionID {
		t.Fatalf("header mismatch: %#v", decoded)
	}
	ianaOption, ok := decoded.Option(OptionIANA)
	if !ok {
		t.Fatal("missing IA_NA")
	}
	decodedIANA, err := DecodeIANAOption(ianaOption)
	if err != nil {
		t.Fatal(err)
	}
	if decodedIANA.IAID != 7 || decodedIANA.T1 != 300 || decodedIANA.T2 != 450 {
		t.Fatalf("unexpected IA_NA: %#v", decodedIANA)
	}
	if len(decodedIANA.Addresses) != 1 || decodedIANA.Addresses[0].Address != address.Address {
		t.Fatalf("unexpected IAADDR: %#v", decodedIANA.Addresses)
	}
	iapdOption, ok := decoded.Option(OptionIAPD)
	if !ok {
		t.Fatal("missing IA_PD")
	}
	decodedIAPD, err := DecodeIAPDOption(iapdOption)
	if err != nil {
		t.Fatal(err)
	}
	if len(decodedIAPD.Prefixes) != 1 || decodedIAPD.Prefixes[0].Prefix != prefix.Prefix {
		t.Fatalf("unexpected IAPREFIX: %#v", decodedIAPD.Prefixes)
	}
	rapid, err := decoded.HasRapidCommit()
	if err != nil || !rapid {
		t.Fatalf("rapid commit: %v %v", rapid, err)
	}
}

func TestMessageRejectsTruncatedOptions(t *testing.T) {
	_, err := ParseMessage([]byte{byte(MessageSolicit), 0, 0, 1, 0, 1, 0, 8, 1})
	if !errors.Is(err, ErrInvalidOption) {
		t.Fatalf("expected invalid option error, got %v", err)
	}
	_, err = ParseOptions([]byte{0, 1, 0})
	if !errors.Is(err, ErrInvalidOption) {
		t.Fatalf("expected invalid option error, got %v", err)
	}
}

func TestEncodeRejectsLifetimeViolations(t *testing.T) {
	_, err := EncodeIANA(IANA{
		IAID: 1,
		T1:   50,
		T2:   80,
		Addresses: []IAAddress{{
			Address:           netip.MustParseAddr("2001:db8::1"),
			PreferredLifetime: 70,
			ValidLifetime:     100,
		}},
	})
	if !errors.Is(err, ErrInvalidLifetimes) {
		t.Fatalf("expected T2 violation, got %v", err)
	}
	_, err = EncodeIAAddr(IAAddress{
		Address:           netip.MustParseAddr("2001:db8::1"),
		PreferredLifetime: 101,
		ValidLifetime:     100,
	})
	if !errors.Is(err, ErrInvalidLifetimes) {
		t.Fatalf("expected preferred/valid violation, got %v", err)
	}
}

func TestStatusOptionRoundTrip(t *testing.T) {
	option := NewStatusOption(Status{Code: StatusNotOnLink, Message: "wrong link"})
	wire, err := option.MarshalBinary()
	if err != nil {
		t.Fatal(err)
	}
	parsed, err := ParseOptions(wire)
	if err != nil {
		t.Fatal(err)
	}
	if len(parsed) != 1 {
		t.Fatalf("expected one option, got %d", len(parsed))
	}
	status, err := ParseStatusOption(parsed[0])
	if err != nil {
		t.Fatal(err)
	}
	if status.Code != StatusNotOnLink || status.Message != "wrong link" {
		t.Fatalf("unexpected status: %#v", status)
	}
}

func TestClientAndServerIDOptionCopy(t *testing.T) {
	duid := []byte{1, 2, 3}
	message := &Message{Options: Options{NewClientIDOption(duid)}}
	got, ok := message.ClientID()
	if !ok || !bytes.Equal(got, duid) {
		t.Fatalf("unexpected ClientID: %x", got)
	}
	got[0] = 9
	again, _ := message.ClientID()
	if again[0] != 1 {
		t.Fatal("ClientID accessor did not copy")
	}
}
