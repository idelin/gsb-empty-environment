package mqtt5sec

import (
	"errors"
	"testing"
)

func TestDecodeConnectRoundTrip(t *testing.T) {
	wire := EncodeConnect("device-1", SCRAMSHA256, []byte("n=user,r=abc"))
	p, n, err := Decode(wire)
	if err != nil {
		t.Fatalf("Decode CONNECT: %v", err)
	}
	if n != len(wire) || p.Type != TypeConnect {
		t.Fatalf("CONNECT framing mismatch: n=%d len=%d type=%d", n, len(wire), p.Type)
	}
	c := p.Connect
	if c.ProtocolName != "MQTT" || c.ProtocolVersion != 5 || c.ClientID != "device-1" {
		t.Fatalf("CONNECT header decoded wrong: %+v", c)
	}
	if c.Properties.AuthenticationMethod != SCRAMSHA256 {
		t.Fatalf("auth method = %q", c.Properties.AuthenticationMethod)
	}
	if string(c.Properties.AuthenticationData) != "n=user,r=abc" {
		t.Fatalf("auth data = %q", c.Properties.AuthenticationData)
	}
}

func TestDecodeAuthPublishSubscribe(t *testing.T) {
	auth := EncodeAuth(ReasonContinueAuth, SCRAMSHA256, []byte("r=xyz,s=..,i=4096"))
	pa, _, err := Decode(auth)
	if err != nil {
		t.Fatalf("Decode AUTH: %v", err)
	}
	if pa.Auth.ReasonCode != ReasonContinueAuth ||
		pa.Auth.Properties.AuthenticationMethod != SCRAMSHA256 {
		t.Fatalf("AUTH decoded wrong: %+v", pa.Auth)
	}

	pub := EncodePublish("a/b/c", 1, 42, []byte("hello"))
	pp, _, err := Decode(pub)
	if err != nil {
		t.Fatalf("Decode PUBLISH: %v", err)
	}
	if pp.Publish.TopicName != "a/b/c" || pp.Publish.QoS != 1 ||
		pp.Publish.PacketID != 42 || string(pp.Publish.Payload) != "hello" {
		t.Fatalf("PUBLISH decoded wrong: %+v", pp.Publish)
	}

	sub := EncodeSubscribe(7, "a/+/c", 1)
	ps, _, err := Decode(sub)
	if err != nil {
		t.Fatalf("Decode SUBSCRIBE: %v", err)
	}
	if ps.Subscribe.PacketID != 7 || len(ps.Subscribe.Subscriptions) != 1 ||
		ps.Subscribe.Subscriptions[0].TopicFilter != "a/+/c" {
		t.Fatalf("SUBSCRIBE decoded wrong: %+v", ps.Subscribe)
	}
}

func TestDecodeRejectsMalformedPackets(t *testing.T) {
	cases := []struct {
		name string
		wire []byte
	}{
		{"too-short", []byte{0x10}},
		{"reserved-type", []byte{0x00, 0x00}},
		{"unsupported-ping", []byte{0xc0, 0x00}},
		{"connect-bad-flags", []byte{0x11, 0x00}},
		{"connect-bad-proto", buildBadConnectProto()},
		{"subscribe-bad-flags", []byte{0x80, 0x00}},
		{"auth-no-reason", []byte{0xf0, 0x00}},
		{"publish-wildcard-topic", EncodePublish("a/+/c", 0, 0, nil)},
	}
	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			if _, _, err := Decode(tc.wire); err == nil {
				t.Fatalf("Decode(% x) expected error, got nil", tc.wire)
			}
		})
	}
}

func buildBadConnectProto() []byte {
	// CONNECT body with wrong protocol name.
	var body []byte
	body = append(body, encString("MQIsdp")...)
	body = append(body, 5, 0, 0, 0)
	body = append(body, encPropertyRegion()...)
	body = append(body, encString("id")...)
	return encFixedHeader(TypeConnect, 0, body)
}

func TestDecodeRejectsTrailingBytes(t *testing.T) {
	// CONNECT whose declared remaining length includes one extra junk byte.
	// CONNECT has a fixed-length payload, so the surplus cannot be absorbed.
	good := EncodeConnect("id", "", nil)
	oldRL, vbiLen, err := DecodeVarInt(good[1:])
	if err != nil {
		t.Fatalf("setup decode VBI: %v", err)
	}
	rl, _ := EncodeVarInt(oldRL + 1)
	bad := make([]byte, 0, len(good)+2)
	bad = append(bad, good[0])
	bad = append(bad, rl...)
	bad = append(bad, good[1+vbiLen:]...) // full valid body
	bad = append(bad, 0x61)               // one extra declared byte
	if _, _, err := Decode(bad); !errors.Is(err, ErrRemainingLengthMismatch) {
		t.Fatalf("trailing bytes err = %v, want ErrRemainingLengthMismatch", err)
	}
}

func TestDecodeRejectsDuplicateProperty(t *testing.T) {
	// CONNECT with two Authentication Method properties.
	var region []byte
	region = append(region, encProperty(propAuthMethod, SCRAMSHA256)...)
	region = append(region, encProperty(propAuthMethod, SCRAMSHA256)...)
	var body []byte
	body = append(body, encString("MQTT")...)
	body = append(body, 5, 0x02, 0, 0)
	body = append(body, encPropertyRegion(region)...)
	body = append(body, encString("id")...)
	wire := encFixedHeader(TypeConnect, 0, body)
	if _, _, err := Decode(wire); !errors.Is(err, ErrMalformedPacket) {
		t.Fatalf("duplicate property err = %v, want ErrMalformedPacket", err)
	}
}

func TestDecodeRejectsDisallowedProperty(t *testing.T) {
	// SUBSCRIBE carrying an Authentication Method (not allowed there).
	var body []byte
	body = append(body, encUint16(1)...)
	region := encProperty(propAuthMethod, SCRAMSHA256)
	body = append(body, encPropertyRegion(region)...)
	body = append(body, encString("a/b")...)
	body = append(body, 0)
	wire := encFixedHeader(TypeSubscribe, 0x02, body)
	if _, _, err := Decode(wire); !errors.Is(err, ErrMalformedPacket) {
		t.Fatalf("disallowed property err = %v, want ErrMalformedPacket", err)
	}
}
