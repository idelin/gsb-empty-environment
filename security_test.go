package amt_test

import (
	"bytes"
	"crypto/hmac"
	"crypto/sha256"
	"encoding/binary"
	"errors"
	"net"
	"testing"
	"time"

	"formal.local/w08-1a555a571c"
)

func newSecurityGuard(t *testing.T, cfg amt.Config) (*amt.Guard, *amt.KeyRing) {
	t.Helper()
	ring, err := amt.NewKeyRing(testMACKey)
	if err != nil {
		t.Fatalf("NewKeyRing: %v", err)
	}
	return amt.NewGuard(ring, cfg), ring
}

func performHandshake(
	t *testing.T,
	guard *amt.Guard,
	flow amt.FiveTuple,
	nonce uint32,
	report []byte,
) (*amt.Packet, []byte) {
	t.Helper()
	if _, err := guard.RegisterRequest(flow, nonce); err != nil {
		t.Fatalf("RegisterRequest: %v", err)
	}
	query, _, err := guard.IssueQuery(flow, nonce, igmpQueryPacket(t), amt.QueryOptions{
		IncludeGatewayInfo: true,
	})
	if err != nil {
		t.Fatalf("IssueQuery: %v", err)
	}
	update := &amt.Packet{
		Type:         amt.TypeMembershipUpdate,
		RequestNonce: nonce,
		MAC:          query.MAC,
		Payload:      report,
	}
	updateBytes := mustMarshal(t, update)
	result, err := guard.AcceptUpdate(updateBytes, flow)
	if err != nil {
		t.Fatalf("AcceptUpdate: %v", err)
	}
	if result.Session.State != amt.StateActive {
		t.Fatalf("session state = %s, want active", result.Session.State)
	}
	return query, updateBytes
}

func TestResponseMACUsesHMACSHA256High48AndTupleBinding(t *testing.T) {
	key := []byte("0123456789abcdef0123456789abcdef")
	nonce := uint32(0x87654321)
	mac, err := amt.ResponseMAC(key, testGatewayIP, testGatewayPort, nonce)
	if err != nil {
		t.Fatal(err)
	}

	h := hmac.New(sha256.New, key)
	h.Write(testGatewayIP.To4())
	var tail [6]byte
	binary.BigEndian.PutUint16(tail[0:2], testGatewayPort)
	binary.BigEndian.PutUint32(tail[2:6], nonce)
	h.Write(tail[:])
	expected := h.Sum(nil)[:amt.MACSize]
	if !bytes.Equal(mac[:], expected) {
		t.Fatalf("MAC = % x, want high 48 bits % x", mac, expected)
	}

	otherIPMAC, _ := amt.ResponseMAC(key, net.ParseIP("203.0.113.9"), testGatewayPort, nonce)
	otherPortMAC, _ := amt.ResponseMAC(key, testGatewayIP, testGatewayPort+1, nonce)
	otherNonceMAC, _ := amt.ResponseMAC(key, testGatewayIP, testGatewayPort, nonce+1)
	if mac == otherIPMAC || mac == otherPortMAC || mac == otherNonceMAC {
		t.Fatal("MAC did not bind source IP, source port and nonce")
	}
}

func TestCompleteHandshakeUpdateAndTeardown(t *testing.T) {
	guard, ring := newSecurityGuard(t, amt.Config{
		MaxGroupRecordsPerUpdate:   8,
		MaxSubscriptionsPerGateway: 8,
	})
	flow := testFlow()
	nonce := uint32(0x12345678)
	report := igmpReportPacket(t, "239.1.1.1", "239.2.2.2")

	query, updateBytes := performHandshake(t, guard, flow, nonce, report)
	if !ring.VerifyResponseMAC(query.MAC[:], flow.Source.IP, flow.Source.Port, nonce) {
		t.Fatal("relay-issued Query MAC failed verification")
	}
	if query.Gateway == nil || query.Gateway.Port != testGatewayPort || !query.Gateway.Address.Equal(testGatewayIP) {
		t.Fatalf("Query gateway fields incorrect: %+v", query.Gateway)
	}
	if count := guard.GatewaySubscriptionCount(flow); count != 2 {
		t.Fatalf("gateway subscription count = %d, want 2", count)
	}

	teardown := &amt.Packet{
		Type:         amt.TypeTeardown,
		RequestNonce: nonce,
		MAC:          query.MAC,
	}
	teardownResult, err := guard.AcceptTeardown(mustMarshal(t, teardown), flow)
	if err != nil {
		t.Fatalf("AcceptTeardown: %v", err)
	}
	if len(teardownResult.Groups) != 2 {
		t.Fatalf("released groups = %v", teardownResult.Groups)
	}
	if guard.SessionCount() != 0 {
		t.Fatalf("session count = %d after teardown", guard.SessionCount())
	}
	if guard.GatewaySubscriptionCount(flow) != 0 {
		t.Fatal("quota ledger was not released")
	}

	if _, err := guard.AcceptUpdate(updateBytes, flow); !errors.Is(err, amt.ErrHandshakeNotFound) {
		t.Fatalf("replayed update after teardown error = %v, want ErrHandshakeNotFound", err)
	}
	if _, err := guard.AcceptTeardown(mustMarshal(t, teardown), flow); !errors.Is(err, amt.ErrHandshakeNotFound) {
		t.Fatalf("replayed teardown after close error = %v, want ErrHandshakeNotFound", err)
	}
}

func TestKeyRotationSmoothGraceThenExpiry(t *testing.T) {
	keyA := bytes.Repeat([]byte("a"), 32)
	keyB := bytes.Repeat([]byte("b"), 32)
	keyC := bytes.Repeat([]byte("c"), 32)
	ring := amt.MustNewKeyRing(keyA)
	guard := amt.NewGuard(ring, amt.Config{
		MaxGroupRecordsPerUpdate:   8,
		MaxSubscriptionsPerGateway: 8,
	})
	flow := testFlow()
	nonce := uint32(0x77)

	if _, err := guard.RegisterRequest(flow, nonce); err != nil {
		t.Fatal(err)
	}
	query, _, err := guard.IssueQuery(flow, nonce, igmpQueryPacket(t), amt.QueryOptions{})
	if err != nil {
		t.Fatal(err)
	}
	oldMAC := query.MAC

	newEpoch, oldEpoch, err := ring.Rotate(keyB)
	if err != nil {
		t.Fatal(err)
	}
	if newEpoch != 2 || oldEpoch != 1 || ring.CurrentEpoch() != 2 || ring.PreviousEpoch() != 1 {
		t.Fatalf("unexpected generations: current=%d previous=%d rotate=%d/%d",
			ring.CurrentEpoch(), ring.PreviousEpoch(), newEpoch, oldEpoch)
	}
	if !ring.VerifyResponseMAC(oldMAC[:], flow.Source.IP, flow.Source.Port, nonce) {
		t.Fatal("previous-generation MAC should remain valid during grace")
	}

	update := &amt.Packet{
		Type:         amt.TypeMembershipUpdate,
		RequestNonce: nonce,
		MAC:          oldMAC,
		Payload:      igmpReportPacket(t, "239.7.7.7"),
	}
	updateBytes := mustMarshal(t, update)
	if _, err := guard.AcceptUpdate(updateBytes, flow); err != nil {
		t.Fatalf("update with grace-key MAC rejected: %v", err)
	}

	if _, _, err := ring.Rotate(keyC); err != nil {
		t.Fatal(err)
	}
	if ring.PreviousEpoch() != 2 {
		t.Fatalf("previous epoch = %d, want 2", ring.PreviousEpoch())
	}
	if ring.VerifyResponseMAC(oldMAC[:], flow.Source.IP, flow.Source.Port, nonce) {
		t.Fatal("expired generation K1 must not verify after second rotation")
	}
	if _, err := guard.AcceptUpdate(updateBytes, flow); !errors.Is(err, amt.ErrMACMismatch) {
		t.Fatalf("expired-key replay error = %v, want ErrMACMismatch", err)
	}

	secondNonce := uint32(0x88)
	if _, err := guard.RegisterRequest(flow, secondNonce); err != nil {
		t.Fatal(err)
	}
	secondQuery, _, err := guard.IssueQuery(flow, secondNonce, igmpQueryPacket(t), amt.QueryOptions{})
	if err != nil {
		t.Fatal(err)
	}
	if !ring.VerifyResponseMAC(secondQuery.MAC[:], flow.Source.IP, flow.Source.Port, secondNonce) {
		t.Fatal("current-generation MAC after second rotation failed")
	}
	secondUpdate := &amt.Packet{
		Type:         amt.TypeMembershipUpdate,
		RequestNonce: secondNonce,
		MAC:          secondQuery.MAC,
		Payload:      igmpReportPacket(t, "239.8.8.8"),
	}
	if _, err := guard.AcceptUpdate(mustMarshal(t, secondUpdate), flow); err != nil {
		t.Fatalf("current-generation handshake failed: %v", err)
	}
}

func TestForgedAndCrossEndpointTeardownRejected(t *testing.T) {
	guard, _ := newSecurityGuard(t, amt.Config{
		MaxGroupRecordsPerUpdate:   8,
		MaxSubscriptionsPerGateway: 8,
	})
	flow := testFlow()
	nonce := uint32(0x4242)
	query, _ := performHandshake(t, guard, flow, nonce, igmpReportPacket(t, "239.3.3.3", "239.4.4.4"))

	forged := &amt.Packet{
		Type:         amt.TypeTeardown,
		RequestNonce: nonce,
		MAC:          [amt.MACSize]byte{0xff, 0xfe, 0xfd, 0xfc, 0xfb, 0xfa},
	}
	if _, err := guard.AcceptTeardown(mustMarshal(t, forged), flow); !errors.Is(err, amt.ErrMACMismatch) {
		t.Fatalf("random forged teardown error = %v", err)
	}

	mutated := &amt.Packet{Type: amt.TypeTeardown, RequestNonce: nonce, MAC: query.MAC}
	mutatedBytes := mustMarshal(t, mutated)
	mutatedBytes[7] ^= 0x01
	if _, err := guard.AcceptTeardown(mutatedBytes, flow); !errors.Is(err, amt.ErrMACMismatch) {
		t.Fatalf("mutated teardown error = %v", err)
	}

	otherIPFlow := amt.UDPFlow(
		&net.UDPAddr{IP: net.ParseIP("203.0.113.77"), Port: 49999},
		&net.UDPAddr{IP: testRelayIP, Port: amt.AMTPort},
	)
	crossIP := &amt.Packet{Type: amt.TypeTeardown, RequestNonce: nonce, MAC: query.MAC}
	if _, err := guard.AcceptTeardown(mustMarshal(t, crossIP), otherIPFlow); !errors.Is(err, amt.ErrMACMismatch) {
		t.Fatalf("cross-IP teardown error = %v", err)
	}

	otherPortFlow := amt.UDPFlow(
		&net.UDPAddr{IP: testGatewayIP, Port: int(testGatewayPort) + 1},
		&net.UDPAddr{IP: testRelayIP, Port: amt.AMTPort},
	)
	if _, err := guard.AcceptTeardown(mustMarshal(t, crossIP), otherPortFlow); !errors.Is(err, amt.ErrMACMismatch) {
		t.Fatalf("cross-port teardown error = %v", err)
	}

	if guard.SessionCount() != 1 {
		t.Fatal("forged teardown closed the legitimate session")
	}
	if guard.GatewaySubscriptionCount(flow) != 2 {
		t.Fatal("legitimate quota state changed after forged teardowns")
	}

	legitimate := &amt.Packet{Type: amt.TypeTeardown, RequestNonce: nonce, MAC: query.MAC}
	if _, err := guard.AcceptTeardown(mustMarshal(t, legitimate), flow); err != nil {
		t.Fatalf("legitimate teardown rejected: %v", err)
	}
	if guard.SessionCount() != 0 {
		t.Fatal("legitimate teardown did not close session")
	}
}

func TestAntiReflectionReplayAcrossEndpointsRejected(t *testing.T) {
	guard, _ := newSecurityGuard(t, amt.Config{
		MaxGroupRecordsPerUpdate:   8,
		MaxSubscriptionsPerGateway: 8,
	})
	flow := testFlow()
	nonce := uint32(0xa1a2a3a4)
	_, updateBytes := performHandshake(t, guard, flow, nonce, igmpReportPacket(t, "239.5.5.5"))

	reflectedFlow := amt.UDPFlow(
		&net.UDPAddr{IP: net.ParseIP("198.51.100.77"), Port: 33333},
		&net.UDPAddr{IP: testRelayIP, Port: amt.AMTPort},
	)
	if _, err := guard.AcceptUpdate(updateBytes, reflectedFlow); !errors.Is(err, amt.ErrMACMismatch) {
		t.Fatalf("reflected update from another endpoint error = %v", err)
	}

	reflectedTeardown := &amt.Packet{
		Type:         amt.TypeTeardown,
		RequestNonce: nonce,
		MAC:          mustParse(t, updateBytes).MAC,
	}
	if _, err := guard.AcceptTeardown(mustMarshal(t, reflectedTeardown), reflectedFlow); !errors.Is(err, amt.ErrMACMismatch) {
		t.Fatalf("reflected teardown from another endpoint error = %v", err)
	}
	if guard.SessionCount() != 1 {
		t.Fatal("reflected replay altered the original session")
	}
}

func TestUpdateWithoutHandshakeIsRejectedEvenWithValidMAC(t *testing.T) {
	guard, ring := newSecurityGuard(t, amt.Config{})
	flow := testFlow()
	nonce := uint32(0xdeadbeef)
	mac, err := ring.CurrentResponseMAC(flow.Source.IP, flow.Source.Port, nonce)
	if err != nil {
		t.Fatal(err)
	}

	update := &amt.Packet{
		Type:         amt.TypeMembershipUpdate,
		RequestNonce: nonce,
		MAC:          mac,
		Payload:      igmpReportPacket(t, "239.6.6.6"),
	}
	if _, err := guard.AcceptUpdate(mustMarshal(t, update), flow); !errors.Is(err, amt.ErrHandshakeNotFound) {
		t.Fatalf("unregistered update error = %v, want ErrHandshakeNotFound", err)
	}

	zeroMACUpdate := &amt.Packet{
		Type:         amt.TypeMembershipUpdate,
		RequestNonce: nonce,
		Payload:      igmpReportPacket(t, "239.6.6.6"),
	}
	if _, err := guard.AcceptUpdate(mustMarshal(t, zeroMACUpdate), flow); !errors.Is(err, amt.ErrMACMismatch) {
		t.Fatalf("zero-MAC update error = %v, want ErrMACMismatch", err)
	}

	teardown := &amt.Packet{Type: amt.TypeTeardown, RequestNonce: nonce, MAC: mac}
	if _, err := guard.AcceptTeardown(mustMarshal(t, teardown), flow); !errors.Is(err, amt.ErrHandshakeNotFound) {
		t.Fatalf("unregistered teardown error = %v, want ErrHandshakeNotFound", err)
	}
}

func TestGatewaySubscriptionQuotaEnforced(t *testing.T) {
	guard, _ := newSecurityGuard(t, amt.Config{
		MaxGroupRecordsPerUpdate:   2,
		MaxSubscriptionsPerGateway: 2,
	})
	flow := testFlow()
	nonce := uint32(0x1111)
	if _, err := guard.RegisterRequest(flow, nonce); err != nil {
		t.Fatal(err)
	}
	query, _, err := guard.IssueQuery(flow, nonce, igmpQueryPacket(t), amt.QueryOptions{})
	if err != nil {
		t.Fatal(err)
	}

	oversized := &amt.Packet{
		Type:         amt.TypeMembershipUpdate,
		RequestNonce: nonce,
		MAC:          query.MAC,
		Payload:      igmpReportPacket(t, "239.10.0.1", "239.10.0.2", "239.10.0.3"),
	}
	if _, err := guard.AcceptUpdate(mustMarshal(t, oversized), flow); !errors.Is(err, amt.ErrSubscriptionLimit) {
		t.Fatalf("oversized report error = %v, want ErrSubscriptionLimit", err)
	}
	if guard.GatewaySubscriptionCount(flow) != 0 {
		t.Fatal("rejected quota update mutated ledger")
	}

	accepted := &amt.Packet{
		Type:         amt.TypeMembershipUpdate,
		RequestNonce: nonce,
		MAC:          query.MAC,
		Payload:      igmpReportPacket(t, "239.10.0.1", "239.10.0.2"),
	}
	if _, err := guard.AcceptUpdate(mustMarshal(t, accepted), flow); err != nil {
		t.Fatalf("two-group update rejected: %v", err)
	}

	third := &amt.Packet{
		Type:         amt.TypeMembershipUpdate,
		RequestNonce: nonce,
		MAC:          query.MAC,
		Payload:      igmpReportPacket(t, "239.10.0.3"),
	}
	if _, err := guard.AcceptUpdate(mustMarshal(t, third), flow); !errors.Is(err, amt.ErrSubscriptionLimit) {
		t.Fatalf("cumulative quota error = %v, want ErrSubscriptionLimit", err)
	}

	teardown := &amt.Packet{Type: amt.TypeTeardown, RequestNonce: nonce, MAC: query.MAC}
	if _, err := guard.AcceptTeardown(mustMarshal(t, teardown), flow); err != nil {
		t.Fatal(err)
	}
	if guard.GatewaySubscriptionCount(flow) != 0 {
		t.Fatal("quota not released after teardown")
	}
}

func TestPendingRequestAndSessionTTLBoundaries(t *testing.T) {
	currentTime := time.Unix(1700000000, 0)
	clock := func() time.Time { return currentTime }
	ring := amt.MustNewKeyRing(testMACKey)
	guard := amt.NewGuard(ring, amt.Config{
		SessionTTL:                 time.Second,
		Now:                        clock,
		MaxGroupRecordsPerUpdate:   8,
		MaxSubscriptionsPerGateway: 8,
	})
	flow := testFlow()
	nonce := uint32(0x2222)

	if _, err := guard.RegisterRequest(flow, nonce); err != nil {
		t.Fatal(err)
	}
	mac, err := ring.CurrentResponseMAC(flow.Source.IP, flow.Source.Port, nonce)
	if err != nil {
		t.Fatal(err)
	}
	pendingUpdate := mustMarshal(t, &amt.Packet{
		Type:         amt.TypeMembershipUpdate,
		RequestNonce: nonce,
		MAC:          mac,
		Payload:      igmpReportPacket(t, "239.11.0.1"),
	})
	if _, err := guard.AcceptUpdate(pendingUpdate, flow); !errors.Is(err, amt.ErrHandshakeIncomplete) {
		t.Fatalf("pending Request update error = %v, want ErrHandshakeIncomplete", err)
	}

	query, _, err := guard.IssueQuery(flow, nonce, igmpQueryPacket(t), amt.QueryOptions{})
	if err != nil {
		t.Fatal(err)
	}
	currentTime = currentTime.Add(2 * time.Second)
	expiredUpdate := mustMarshal(t, &amt.Packet{
		Type:         amt.TypeMembershipUpdate,
		RequestNonce: nonce,
		MAC:          query.MAC,
		Payload:      igmpReportPacket(t, "239.11.0.2"),
	})
	if _, err := guard.AcceptUpdate(expiredUpdate, flow); !errors.Is(err, amt.ErrHandshakeExpired) {
		t.Fatalf("expired session update error = %v, want ErrHandshakeExpired", err)
	}
	if guard.SessionCount() != 0 {
		t.Fatal("expired session was not removed")
	}
}
