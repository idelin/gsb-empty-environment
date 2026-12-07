package amt_test

import (
	"bytes"
	"net"
	"testing"
	"time"

	"formal.local/w08-1a555a571c"
)

var testMACKey = bytes.Repeat([]byte("amt-test-secret-"), 4)

var (
	testGatewayIP   = net.ParseIP("192.0.2.10")
	testGatewayPort = uint16(41000)
	testRelayIP     = net.ParseIP("198.51.100.1")
)

func testFlow() amt.FiveTuple {
	return amt.UDPFlow(
		&net.UDPAddr{IP: testGatewayIP, Port: int(testGatewayPort)},
		&net.UDPAddr{IP: testRelayIP, Port: amt.AMTPort},
	)
}

func mustMarshal(t *testing.T, packet *amt.Packet) []byte {
	t.Helper()
	data, err := packet.MarshalBinary()
	if err != nil {
		t.Fatalf("MarshalBinary(%s): %v", packet.Type, err)
	}
	return data
}

func mustParse(t *testing.T, data []byte) *amt.Packet {
	t.Helper()
	packet, err := amt.ParsePacket(data)
	if err != nil {
		t.Fatalf("ParsePacket: %v", err)
	}
	return packet
}

func igmpReportPacket(t *testing.T, groups ...string) []byte {
	t.Helper()
	records := make([]amt.RecordSpec, 0, len(groups))
	for i, group := range groups {
		records = append(records, amt.RecordSpec{
			Type:  1,
			Group: net.ParseIP(group),
			Sources: []net.IP{
				net.ParseIP("198.51.100." + string(rune('2'+i))),
			},
		})
	}
	packet, err := amt.BuildIGMPv3ReportPacket(
		testGatewayIP, net.IPv4(224, 0, 0, 1), records,
	)
	if err != nil {
		t.Fatalf("BuildIGMPv3ReportPacket: %v", err)
	}
	return packet
}

func mldReportPacket(t *testing.T) []byte {
	t.Helper()
	records := []amt.RecordSpec{{
		Type:    1,
		Group:   net.ParseIP("ff3e::1"),
		Sources: []net.IP{net.ParseIP("2001:db8::1")},
	}}
	packet, err := amt.BuildMLDv2ReportPacket(
		net.ParseIP("2001:db8::10"), net.ParseIP("ff02::1"), records,
	)
	if err != nil {
		t.Fatalf("BuildMLDv2ReportPacket: %v", err)
	}
	return packet
}

func igmpQueryPacket(t *testing.T) []byte {
	t.Helper()
	packet, err := amt.BuildIGMPv3GeneralQuery(testRelayIP, net.IPv4(224, 0, 0, 1))
	if err != nil {
		t.Fatalf("BuildIGMPv3GeneralQuery: %v", err)
	}
	return packet
}

func waitUntil(t *testing.T, timeout time.Duration, condition func() bool, message string) {
	t.Helper()
	deadline := time.Now().Add(timeout)
	for time.Now().Before(deadline) {
		if condition() {
			return
		}
		time.Sleep(5 * time.Millisecond)
	}
	t.Fatalf("timed out waiting for %s", message)
}
