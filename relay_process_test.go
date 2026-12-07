package amt_test

import (
	"errors"
	"testing"

	"formal.local/w08-1a555a571c"
)

func TestRelayProcessDatagramFullSecurityFlow(t *testing.T) {
	ring := amt.MustNewKeyRing(testMACKey)
	guard := amt.NewGuard(ring, amt.Config{
		MaxGroupRecordsPerUpdate:   8,
		MaxSubscriptionsPerGateway: 8,
	})
	relay := amt.NewRelay(amt.RelayConfig{
		Guard:        guard,
		RelayAddress: testRelayIP,
	})
	flow := testFlow()

	discoveryNonce := uint32(0x10203040)
	discovery := mustMarshal(t, &amt.Packet{
		Type:           amt.TypeRelayDiscovery,
		DiscoveryNonce: discoveryNonce,
	})
	advertisement, err := relay.ProcessDatagram(discovery, flow)
	if err != nil {
		t.Fatalf("ProcessDatagram(Discovery): %v", err)
	}
	advertisementPacket := mustParse(t, mustMarshal(t, advertisement))
	if advertisementPacket.Type != amt.TypeRelayAdvertisement ||
		advertisementPacket.DiscoveryNonce != discoveryNonce ||
		!advertisementPacket.RelayAddress.Equal(testRelayIP) {
		t.Fatalf("bad advertisement through Relay: %+v", advertisementPacket)
	}

	nonce := uint32(0x50607080)
	request := mustMarshal(t, &amt.Packet{Type: amt.TypeRequest, RequestNonce: nonce})
	query, err := relay.ProcessDatagram(request, flow)
	if err != nil {
		t.Fatalf("ProcessDatagram(Request): %v", err)
	}
	if query.Type != amt.TypeMembershipQuery || query.RequestNonce != nonce {
		t.Fatalf("bad query through Relay: %+v", query)
	}
	if !ring.VerifyResponseMAC(query.MAC[:], flow.Source.IP, flow.Source.Port, nonce) {
		t.Fatal("Relay Query MAC mismatch")
	}

	update := mustMarshal(t, &amt.Packet{
		Type:         amt.TypeMembershipUpdate,
		RequestNonce: nonce,
		MAC:          query.MAC,
		Payload:      igmpReportPacket(t, "239.20.20.1"),
	})
	if response, err := relay.ProcessDatagram(update, flow); err != nil || response != nil {
		t.Fatalf("ProcessDatagram(Update) = %v, %v; want nil response", response, err)
	}
	if guard.GatewaySubscriptionCount(flow) != 1 {
		t.Fatal("Relay did not admit update subscription")
	}

	forgedTeardown := mustMarshal(t, &amt.Packet{
		Type:         amt.TypeTeardown,
		RequestNonce: nonce,
		MAC:          [amt.MACSize]byte{9, 8, 7, 6, 5, 4},
	})
	if _, err := relay.ProcessDatagram(forgedTeardown, flow); !errors.Is(err, amt.ErrMACMismatch) {
		t.Fatalf("forged teardown through Relay error = %v", err)
	}
	if guard.SessionCount() != 1 {
		t.Fatal("forged teardown through Relay closed session")
	}

	legitimateTeardown := mustMarshal(t, &amt.Packet{
		Type:         amt.TypeTeardown,
		RequestNonce: nonce,
		MAC:          query.MAC,
	})
	if response, err := relay.ProcessDatagram(legitimateTeardown, flow); err != nil || response != nil {
		t.Fatalf("legitimate teardown through Relay = %v, %v", response, err)
	}
	if guard.SessionCount() != 0 {
		t.Fatal("Relay did not close authenticated teardown session")
	}
}
