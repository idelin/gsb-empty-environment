package amt_test

import (
	"errors"
	"net"
	"syscall"
	"testing"
	"time"

	"formal.local/w08-1a555a571c"
)

func TestUDPRelayFullHandshakeAndForgedTeardown(t *testing.T) {
	ring := amt.MustNewKeyRing(testMACKey)
	guard := amt.NewGuard(ring, amt.Config{
		MaxGroupRecordsPerUpdate:   8,
		MaxSubscriptionsPerGateway: 8,
	})
	errorCh := make(chan error, 16)

	conn, err := net.ListenUDP("udp", &net.UDPAddr{IP: net.IPv4(127, 0, 0, 1), Port: 0})
	if err != nil {
		if errors.Is(err, syscall.EPERM) {
			t.Skipf("UDP bind is unavailable in this sandbox: %v", err)
		}
		t.Fatal(err)
	}
	defer conn.Close()
	serverAddr := conn.LocalAddr().(*net.UDPAddr)

	relay := amt.NewRelay(amt.RelayConfig{
		Guard:        guard,
		RelayAddress: net.IPv4(127, 0, 0, 1),
		OnError: func(err error, _ amt.FiveTuple) {
			errorCh <- err
		},
	})
	go func() { _ = relay.Serve(conn) }()

	client, err := net.DialUDP("udp", nil, serverAddr)
	if err != nil {
		t.Fatal(err)
	}
	defer client.Close()

	readResponse := func() *amt.Packet {
		t.Helper()
		if err := client.SetReadDeadline(time.Now().Add(3 * time.Second)); err != nil {
			t.Fatal(err)
		}
		buffer := make([]byte, 65535)
		n, err := client.Read(buffer)
		if err != nil {
			t.Fatalf("read AMT response: %v", err)
		}
		return mustParse(t, buffer[:n])
	}
	writePacket := func(packet *amt.Packet) {
		t.Helper()
		data := mustMarshal(t, packet)
		if _, err := client.Write(data); err != nil {
			t.Fatalf("write %s: %v", packet.Type, err)
		}
	}

	discoveryNonce := uint32(0x44495343)
	writePacket(&amt.Packet{Type: amt.TypeRelayDiscovery, DiscoveryNonce: discoveryNonce})
	advertisement := readResponse()
	if advertisement.Type != amt.TypeRelayAdvertisement || advertisement.DiscoveryNonce != discoveryNonce {
		t.Fatalf("bad advertisement: %+v", advertisement)
	}
	if !advertisement.RelayAddress.Equal(net.IPv4(127, 0, 0, 1)) {
		t.Fatalf("advertised relay = %v", advertisement.RelayAddress)
	}

	nonce := uint32(0x51554553)
	writePacket(&amt.Packet{Type: amt.TypeRequest, RequestNonce: nonce})
	query := readResponse()
	if query.Type != amt.TypeMembershipQuery || query.RequestNonce != nonce {
		t.Fatalf("bad query: %+v", query)
	}
	clientAddr := client.LocalAddr().(*net.UDPAddr)
	flow := amt.UDPFlow(clientAddr, serverAddr)
	if !ring.VerifyResponseMAC(query.MAC[:], clientAddr.IP, uint16(clientAddr.Port), nonce) {
		t.Fatal("UDP Query MAC does not match observed client tuple")
	}
	if query.Gateway == nil || query.Gateway.Port != uint16(clientAddr.Port) {
		t.Fatalf("UDP Query gateway info = %+v", query.Gateway)
	}

	update := &amt.Packet{
		Type:         amt.TypeMembershipUpdate,
		RequestNonce: nonce,
		MAC:          query.MAC,
		Payload:      igmpReportPacket(t, "239.10.10.1"),
	}
	writePacket(update)
	waitUntil(t, 2*time.Second, func() bool {
		return guard.GatewaySubscriptionCount(flow) == 1
	}, "UDP Membership Update quota")

	attacker, err := net.DialUDP("udp", nil, serverAddr)
	if err != nil {
		t.Fatal(err)
	}
	defer attacker.Close()
	forgedTeardown := &amt.Packet{
		Type:         amt.TypeTeardown,
		RequestNonce: nonce,
		MAC:          [amt.MACSize]byte{0x01, 0x02, 0x03, 0x04, 0x05, 0x06},
	}
	if _, err := attacker.Write(mustMarshal(t, forgedTeardown)); err != nil {
		t.Fatal(err)
	}
	select {
	case err := <-errorCh:
		if !errors.Is(err, amt.ErrMACMismatch) {
			t.Fatalf("attacker error = %v, want ErrMACMismatch", err)
		}
	case <-time.After(3 * time.Second):
		t.Fatal("relay did not reject forged UDP Teardown")
	}
	if guard.SessionCount() != 1 {
		t.Fatal("forged UDP Teardown closed the legitimate session")
	}

	legitimateTeardown := &amt.Packet{
		Type:         amt.TypeTeardown,
		RequestNonce: nonce,
		MAC:          query.MAC,
	}
	writePacket(legitimateTeardown)
	waitUntil(t, 2*time.Second, func() bool {
		return guard.SessionCount() == 0
	}, "legitimate UDP Teardown closure")
}
