package amt_test

import (
	"bytes"
	"encoding/binary"
	"errors"
	"net"
	"testing"

	"formal.local/w08-1a555a571c"
)

func TestParseAllSevenMessageTypes(t *testing.T) {
	mac := [amt.MACSize]byte{0x00, 0x11, 0x22, 0x33, 0x44, 0x55}
	report := igmpReportPacket(t, "239.1.1.1")
	dataPayload, err := amt.WrapIPv4([]byte("multicast-payload"), 17, testRelayIP, net.ParseIP("239.2.2.2"), 1)
	if err != nil {
		t.Fatal(err)
	}

	tests := []struct {
		name   string
		packet *amt.Packet
		check  func(*testing.T, *amt.Packet)
	}{
		{
			name: "Relay Discovery",
			packet: &amt.Packet{
				Type:           amt.TypeRelayDiscovery,
				DiscoveryNonce: 0x01020304,
			},
			check: func(t *testing.T, got *amt.Packet) {
				if got.DiscoveryNonce != 0x01020304 {
					t.Fatalf("discovery nonce = 0x%08x", got.DiscoveryNonce)
				}
			},
		},
		{
			name: "Relay Advertisement IPv4",
			packet: &amt.Packet{
				Type:           amt.TypeRelayAdvertisement,
				DiscoveryNonce: 0xaabbccdd,
				RelayAddress:   testRelayIP,
			},
			check: func(t *testing.T, got *amt.Packet) {
				if got.DiscoveryNonce != 0xaabbccdd || !got.RelayAddress.Equal(testRelayIP) {
					t.Fatalf("bad advertisement: nonce=%x addr=%v", got.DiscoveryNonce, got.RelayAddress)
				}
			},
		},
		{
			name: "Relay Advertisement IPv6",
			packet: &amt.Packet{
				Type:           amt.TypeRelayAdvertisement,
				DiscoveryNonce: 0x12345678,
				RelayAddress:   net.ParseIP("2001:db8::1"),
			},
			check: func(t *testing.T, got *amt.Packet) {
				if !got.RelayAddress.Equal(net.ParseIP("2001:db8::1")) {
					t.Fatalf("bad IPv6 relay address: %v", got.RelayAddress)
				}
			},
		},
		{
			name: "Request IGMP",
			packet: &amt.Packet{
				Type:         amt.TypeRequest,
				RequestNonce: 0x99887766,
			},
			check: func(t *testing.T, got *amt.Packet) {
				if got.RequestNonce != 0x99887766 || got.RequestPFlag {
					t.Fatalf("bad Request: nonce=%x p=%v", got.RequestNonce, got.RequestPFlag)
				}
			},
		},
		{
			name: "Request MLD P Flag",
			packet: &amt.Packet{
				Type:         amt.TypeRequest,
				RequestNonce: 0x11112222,
				RequestPFlag: true,
			},
			check: func(t *testing.T, got *amt.Packet) {
				if !got.RequestPFlag {
					t.Fatal("P flag was not parsed")
				}
			},
		},
		{
			name: "Membership Query with Gateway Info and L",
			packet: &amt.Packet{
				Type:         amt.TypeMembershipQuery,
				RequestNonce: 0x55667788,
				MAC:          mac,
				QueryLFlag:   true,
				Gateway: &amt.GatewayInfo{
					Address: testGatewayIP,
					Port:    testGatewayPort,
				},
				Payload: igmpQueryPacket(t),
			},
			check: func(t *testing.T, got *amt.Packet) {
				if got.RequestNonce != 0x55667788 || got.MAC != mac {
					t.Fatalf("bad Query nonce/MAC")
				}
				if !got.QueryGFlag || !got.QueryLFlag || got.Gateway == nil {
					t.Fatalf("flags/gateway not parsed: G=%v L=%v gw=%+v", got.QueryGFlag, got.QueryLFlag, got.Gateway)
				}
				if got.Gateway.Port != testGatewayPort || !got.Gateway.Address.Equal(testGatewayIP) {
					t.Fatalf("bad gateway info: %+v", got.Gateway)
				}
				if len(got.Payload) != len(igmpQueryPacket(t)) {
					t.Fatalf("query payload length = %d", len(got.Payload))
				}
			},
		},
		{
			name: "Membership Update IGMPv3",
			packet: &amt.Packet{
				Type:         amt.TypeMembershipUpdate,
				RequestNonce: 0xabcdef01,
				MAC:          mac,
				Payload:      report,
			},
			check: func(t *testing.T, got *amt.Packet) {
				if got.Type != amt.TypeMembershipUpdate || got.RequestNonce != 0xabcdef01 || got.MAC != mac {
					t.Fatal("bad Update header")
				}
				if !bytes.Equal(got.Payload, report) {
					t.Fatal("Update payload changed")
				}
			},
		},
		{
			name: "Multicast Data",
			packet: &amt.Packet{
				Type:    amt.TypeMulticastData,
				Payload: dataPayload,
			},
			check: func(t *testing.T, got *amt.Packet) {
				if !bytes.Equal(got.Payload, dataPayload) || got.Payload[0]>>4 != 4 {
					t.Fatal("Multicast Data payload not preserved")
				}
			},
		},
		{
			name: "Teardown",
			packet: &amt.Packet{
				Type:         amt.TypeTeardown,
				RequestNonce: 0x0fedcba9,
				MAC:          mac,
			},
			check: func(t *testing.T, got *amt.Packet) {
				if got.RequestNonce != 0x0fedcba9 || got.MAC != mac {
					t.Fatal("bad Teardown header")
				}
			},
		},
	}

	for _, tc := range tests {
		t.Run(tc.name, func(t *testing.T) {
			data := mustMarshal(t, tc.packet)
			if first := data[0]; first&0x0f != uint8(tc.packet.Type) || first>>4 != 0 {
				t.Fatalf("first byte = 0x%02x, want version 0 and type 0x%02x", first, tc.packet.Type)
			}
			got := mustParse(t, data)
			tc.check(t, got)
		})
	}
}

func TestWireHeaderOffsetsAndLengths(t *testing.T) {
	nonce := uint32(0x0a0b0c0d)
	mac := [amt.MACSize]byte{0x10, 0x20, 0x30, 0x40, 0x50, 0x60}

	request := mustMarshal(t, &amt.Packet{Type: amt.TypeRequest, RequestNonce: nonce})
	if len(request) != 8 || request[0] != 0x03 {
		t.Fatalf("request wire = % x", request)
	}
	if got := binary.BigEndian.Uint32(request[4:8]); got != nonce {
		t.Fatalf("request nonce offset = 0x%08x", got)
	}

	teardown := mustMarshal(t, &amt.Packet{Type: amt.TypeTeardown, RequestNonce: nonce, MAC: mac})
	if len(teardown) != 12 || teardown[0] != 0x07 {
		t.Fatalf("teardown wire = % x", teardown)
	}
	if !bytes.Equal(teardown[2:8], mac[:]) {
		t.Fatalf("MAC offset wrong: % x", teardown[2:8])
	}
	if got := binary.BigEndian.Uint32(teardown[8:12]); got != nonce {
		t.Fatalf("nonce offset wrong: 0x%08x", got)
	}
}

func TestReservedBitsAreStrict(t *testing.T) {
	mac := [amt.MACSize]byte{1, 2, 3, 4, 5, 6}
	valid := map[string][]byte{
		"Discovery":     mustMarshal(t, &amt.Packet{Type: amt.TypeRelayDiscovery, DiscoveryNonce: 1}),
		"Advertisement": mustMarshal(t, &amt.Packet{Type: amt.TypeRelayAdvertisement, DiscoveryNonce: 1, RelayAddress: testRelayIP}),
		"Request":       mustMarshal(t, &amt.Packet{Type: amt.TypeRequest, RequestNonce: 1}),
		"Query":         mustMarshal(t, &amt.Packet{Type: amt.TypeMembershipQuery, RequestNonce: 1, MAC: mac, Payload: []byte("q")}),
		"Update":        mustMarshal(t, &amt.Packet{Type: amt.TypeMembershipUpdate, RequestNonce: 1, MAC: mac, Payload: igmpReportPacket(t)}),
		"Data":          mustMarshal(t, &amt.Packet{Type: amt.TypeMulticastData, Payload: []byte{0x45, 0, 0, 20}}),
		"Teardown":      mustMarshal(t, &amt.Packet{Type: amt.TypeTeardown, RequestNonce: 1, MAC: mac}),
	}

	mutations := map[string]int{
		"Discovery":     1,
		"Advertisement": 2,
		"Request":       2,
		"Query":         1,
		"Update":        1,
		"Data":          3,
		"Teardown":      1,
	}

	for name, offset := range mutations {
		t.Run(name, func(t *testing.T) {
			data := append([]byte(nil), valid[name]...)
			data[offset] |= 0x01
			_, err := amt.ParsePacket(data)
			if !errors.Is(err, amt.ErrReservedBits) {
				t.Fatalf("expected ErrReservedBits, got %v", err)
			}
		})
	}

	pFlagRequest := mustMarshal(t, &amt.Packet{Type: amt.TypeRequest, RequestNonce: 1, RequestPFlag: true})
	if _, err := amt.ParsePacket(pFlagRequest); err != nil {
		t.Fatalf("defined P flag rejected: %v", err)
	}

	smuggled := append([]byte(nil), pFlagRequest...)
	smuggled[1] |= 0x02
	if _, err := amt.ParsePacket(smuggled); !errors.Is(err, amt.ErrReservedBits) {
		t.Fatalf("undefined Request flag accepted: %v", err)
	}

	if _, err := amt.ParsePacket([]byte{0x11, 0, 0, 0}); !errors.Is(err, amt.ErrBadVersion) {
		t.Fatalf("bad version error = %v", err)
	}
	if _, err := amt.ParsePacket([]byte{0x08, 0, 0, 0}); !errors.Is(err, amt.ErrUnknownType) {
		t.Fatalf("unknown type error = %v", err)
	}
	if _, err := amt.ParsePacket([]byte{0x01}); !errors.Is(err, amt.ErrShortPacket) {
		t.Fatalf("short packet error = %v", err)
	}
}
