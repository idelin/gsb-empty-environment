package pcp_test

import (
	"bytes"
	"encoding/binary"
	"net"
	"strconv"
	"sync"
	"testing"
	"time"

	"prescreen.local/ps-523d9a6c13/pcp"
)

type fakeClock struct {
	now time.Time
}

func (c *fakeClock) Now() time.Time { return c.now }

func mustAddress(t *testing.T, text string) pcp.Address {
	t.Helper()
	address, err := pcp.ParseAddress(text)
	if err != nil {
		t.Fatalf("ParseAddress(%q): %v", text, err)
	}
	return address
}

func ipv4(text string) pcp.Address {
	return pcp.AddressFromIP(net.ParseIP(text))
}

func testNonce(value byte) pcp.Nonce {
	var nonce pcp.Nonce
	nonce[0] = value
	nonce[11] = 0xee
	return nonce
}

func newTestServer(t *testing.T, start time.Time) (*pcp.Server, *fakeClock) {
	t.Helper()
	clock := &fakeClock{now: start}
	config := pcp.DefaultConfig()
	config.Now = clock.Now
	config.ExternalAddress = ipv4("203.0.113.10")
	return pcp.NewServer(config), clock
}

func mapRequest(client string, nonce pcp.Nonce, protocol uint8, internalPort, externalPort uint16, lifetime uint32, options ...pcp.Option) *pcp.Message {
	return pcp.NewMapRequest(ipv4(client), nonce, protocol, internalPort, externalPort, lifetime, options...)
}

func TestMapRequestWireLayoutAndOptions(t *testing.T) {
	nonce := testNonce(0x42)
	remote := ipv4("203.0.113.5")
	request := pcp.NewMapRequest(
		ipv4("10.0.0.1"), nonce, 17, 8080, 45000, 300,
		pcp.PreferFailureOption(),
		pcp.NewFilterOption(remote, 5000),
	)

	packet, err := request.Encode()
	if err != nil {
		t.Fatalf("Encode: %v", err)
	}
	if len(packet) != 88 {
		t.Fatalf("packet length = %d, want 88", len(packet))
	}
	if packet[0] != pcp.ProtocolVersion {
		t.Errorf("Version = %d, want %d", packet[0], pcp.ProtocolVersion)
	}
	if packet[1] != 0x01 {
		t.Errorf("request opcode byte = %#02x, want 0x01 (R=0, MAP=1)", packet[1])
	}
	if got := binary.BigEndian.Uint32(packet[4:8]); got != 300 {
		t.Errorf("Lifetime = %d, want 300", got)
	}

	wantClient := make([]byte, 16)
	wantClient[10], wantClient[11] = 0xff, 0xff
	copy(wantClient[12:], net.ParseIP("10.0.0.1").To4())
	if !bytes.Equal(packet[8:24], wantClient) {
		t.Errorf("ClientIP = %x, want IPv4-mapped %x", packet[8:24], wantClient)
	}
	if !bytes.Equal(packet[24:36], nonce[:]) {
		t.Errorf("Nonce = %x, want %x", packet[24:36], nonce[:])
	}
	if packet[36] != 17 {
		t.Errorf("Protocol = %d, want UDP/17", packet[36])
	}
	if got := binary.BigEndian.Uint16(packet[40:42]); got != 8080 {
		t.Errorf("InternalPort = %d, want 8080", got)
	}
	if got := binary.BigEndian.Uint16(packet[42:44]); got != 45000 {
		t.Errorf("SuggestedExternalPort = %d, want 45000", got)
	}
	wantExternal := pcp.AddressFromIP(net.IPv4zero)
	if !bytes.Equal(packet[44:60], wantExternal[:]) {
		t.Errorf("SuggestedExternalIP = %x, want %x", packet[44:60], wantExternal[:])
	}

	if packet[60] != 0x02 || packet[61] != 0x00 {
		t.Errorf("PREFER_FAILURE header = %x %x", packet[60], packet[61])
	}
	if length := binary.BigEndian.Uint16(packet[62:64]); length != 0 {
		t.Errorf("PREFER_FAILURE length = %d, want 0", length)
	}
	if packet[64] != 0x03 {
		t.Errorf("FILTER code byte = %#02x, want 0x03", packet[64])
	}
	if length := binary.BigEndian.Uint16(packet[66:68]); length != 20 {
		t.Errorf("FILTER length = %d, want 20", length)
	}
	if port := binary.BigEndian.Uint16(packet[70:72]); port != 5000 {
		t.Errorf("FilterPort = %d, want 5000", port)
	}
	if !bytes.Equal(packet[72:88], remote[:]) {
		t.Errorf("FilteredRemoteIP = %x, want %x", packet[72:88], remote[:])
	}

	decoded, err := pcp.Decode(packet)
	if err != nil {
		t.Fatalf("Decode: %v", err)
	}
	if decoded.Response || decoded.Opcode != pcp.OpMap {
		t.Fatalf("decoded header = response:%v opcode:%s", decoded.Response, decoded.Opcode)
	}
	if len(decoded.Options) != 2 {
		t.Fatalf("options count = %d, want 2", len(decoded.Options))
	}
	if decoded.Options[0].Code != pcp.OptionPreferFailure {
		t.Errorf("option[0] = %s", decoded.Options[0].Code)
	}
	filter, err := decoded.Options[1].Filter()
	if err != nil {
		t.Fatalf("Filter: %v", err)
	}
	if filter.RemotePort != 5000 || filter.RemoteAddr != remote {
		t.Errorf("decoded filter = %+v", filter)
	}

	reencoded, err := decoded.Encode()
	if err != nil {
		t.Fatalf("re-encode: %v", err)
	}
	if !bytes.Equal(reencoded, packet) {
		t.Fatal("decode/encode round trip changed wire bytes")
	}
}

func TestPeerResponseWireLayout(t *testing.T) {
	nonce := testNonce(0x55)
	response := &pcp.Message{
		Version:      pcp.ProtocolVersion,
		Response:     true,
		Opcode:       pcp.OpPeer,
		ResultCode:   pcp.ResultSuccess,
		Lifetime:     120,
		EpochTime:    1234,
		Nonce:        nonce,
		Protocol:     6,
		InternalPort: 443,
		ExternalPort: 8443,
		ExternalIP:   ipv4("203.0.113.10"),
		RemotePort:   5000,
		RemoteIP:     ipv4("198.51.100.9"),
	}

	packet, err := response.Encode()
	if err != nil {
		t.Fatalf("Encode: %v", err)
	}
	if len(packet) != 80 {
		t.Fatalf("PEER response length = %d, want 80", len(packet))
	}
	if packet[1] != 0x82 {
		t.Errorf("response opcode byte = %#02x, want 0x82", packet[1])
	}
	if packet[2] != 0 || packet[3] != 0 {
		t.Errorf("response reserved/result = %d/%d", packet[2], packet[3])
	}
	if got := binary.BigEndian.Uint32(packet[4:8]); got != 120 {
		t.Errorf("Lifetime = %d, want 120", got)
	}
	if got := binary.BigEndian.Uint32(packet[8:12]); got != 1234 {
		t.Errorf("EpochTime = %d, want 1234", got)
	}
	if got := binary.BigEndian.Uint16(packet[60:62]); got != 5000 {
		t.Errorf("RemotePeerPort = %d, want 5000", got)
	}
	if want := ipv4("198.51.100.9"); !bytes.Equal(packet[64:80], want[:]) {
		t.Errorf("RemotePeerIP = %x, want %x", packet[64:80], want[:])
	}

	decoded, err := pcp.Decode(packet)
	if err != nil {
		t.Fatalf("Decode: %v", err)
	}
	if !decoded.Response || decoded.Opcode != pcp.OpPeer || decoded.ResultCode != pcp.ResultSuccess {
		t.Fatalf("decoded response = %+v", decoded)
	}
	if decoded.EpochTime != 1234 || decoded.RemotePort != 5000 || decoded.RemoteIP != ipv4("198.51.100.9") {
		t.Fatalf("decoded PEER fields mismatch: %+v", decoded)
	}
}

func TestRFCResultCodeValues(t *testing.T) {
	if uint8(pcp.ResultNotAuthorized) != 2 {
		t.Errorf("NOT_AUTHORIZED = %d, want RFC value 2", uint8(pcp.ResultNotAuthorized))
	}
	if uint8(pcp.ResultCannotProvideExternal) != 11 {
		t.Errorf("CANNOT_PROVIDE_EXTERNAL = %d, want RFC value 11", uint8(pcp.ResultCannotProvideExternal))
	}
	if uint8(pcp.ResultExcessiveRemotePeers) != 13 {
		t.Errorf("EXCESSIVE_REMOTE_PEERS = %d, want RFC value 13", uint8(pcp.ResultExcessiveRemotePeers))
	}
}

func TestPortContentionAndPreferFailure(t *testing.T) {
	server, _ := newTestServer(t, time.Unix(1700000000, 0))
	nonceA := testNonce(1)

	requestA := mapRequest("10.0.0.1", nonceA, 17, 8080, 45000, 300)
	responseA := server.HandleMessage(requestA)
	if responseA.ResultCode != pcp.ResultSuccess {
		t.Fatalf("client A MAP failed: %s", responseA.ResultCode)
	}
	if responseA.ExternalPort != 45000 || responseA.ExternalIP != ipv4("203.0.113.10") {
		t.Fatalf("A assigned endpoint = %s:%d", responseA.ExternalIP, responseA.ExternalPort)
	}

	nonceB := testNonce(2)
	requestB := mapRequest("10.0.0.2", nonceB, 17, 9090, 45000, 300, pcp.PreferFailureOption())
	responseB := server.HandleMessage(requestB)
	if responseB.ResultCode != pcp.ResultCannotProvideExternal {
		t.Fatalf("contended PREFER_FAILURE result = %s, want CANNOT_PROVIDE_EXTERNAL", responseB.ResultCode)
	}
	if responseB.Nonce != nonceB {
		t.Errorf("error response nonce = %s, want forged/requester nonce %s", responseB.Nonce, nonceB)
	}
	if _, ok := server.Table().Get(pcp.Key{
		InternalAddr: ipv4("10.0.0.2"), Protocol: 17, InternalPort: 9090, Nonce: nonceB,
	}); ok {
		t.Fatal("failed PREFER_FAILURE request created a mapping")
	}

	nonceC := testNonce(3)
	requestC := mapRequest("10.0.0.3", nonceC, 17, 9091, 45000, 300)
	responseC := server.HandleMessage(requestC)
	if responseC.ResultCode != pcp.ResultSuccess {
		t.Fatalf("fallback MAP failed: %s", responseC.ResultCode)
	}
	if responseC.ExternalPort == 45000 {
		t.Fatal("server assigned contended port without PREFER_FAILURE")
	}
	if responseC.ExternalPort != 45001 {
		t.Errorf("fallback port = %d, want first free port 45001", responseC.ExternalPort)
	}

	ownerA, ok := server.Table().Get(pcp.Key{
		InternalAddr: ipv4("10.0.0.1"), Protocol: 17, InternalPort: 8080, Nonce: nonceA,
	})
	if !ok {
		t.Fatal("client A mapping disappeared during contention")
	}
	if ownerA.ExternalPort != 45000 {
		t.Errorf("A external port changed to %d", ownerA.ExternalPort)
	}
	if server.Table().Len() != 2 {
		t.Errorf("table length = %d, want isolated A and C mappings", server.Table().Len())
	}
}

func TestNonceForgeryIntercepted(t *testing.T) {
	server, _ := newTestServer(t, time.Unix(1700000000, 0))
	ownerNonce := testNonce(10)
	ownerKey := pcp.Key{
		InternalAddr: ipv4("10.0.0.10"), Protocol: 17, InternalPort: 8080, Nonce: ownerNonce,
	}

	response := server.HandleMessage(mapRequest("10.0.0.10", ownerNonce, 17, 8080, 45000, 300))
	if response.ResultCode != pcp.ResultSuccess {
		t.Fatalf("owner create failed: %s", response.ResultCode)
	}

	forgedNonce := testNonce(99)
	forgedRenew := mapRequest("10.0.0.10", forgedNonce, 17, 8080, 45000, 300)
	forgedResponse := server.HandleMessage(forgedRenew)
	if forgedResponse.ResultCode != pcp.ResultNotAuthorized {
		t.Fatalf("forged renewal result = %s, want NOT_AUTHORIZED", forgedResponse.ResultCode)
	}
	if forgedResponse.Nonce != forgedNonce {
		t.Errorf("forged response did not echo attacker nonce")
	}

	forgedDelete := mapRequest("10.0.0.10", forgedNonce, 17, 8080, 45000, 0)
	forgedDeleteResponse := server.HandleMessage(forgedDelete)
	if forgedDeleteResponse.ResultCode != pcp.ResultNotAuthorized {
		t.Fatalf("forged deletion result = %s, want NOT_AUTHORIZED", forgedDeleteResponse.ResultCode)
	}

	owner, ok := server.Table().Get(ownerKey)
	if !ok {
		t.Fatal("owner mapping was removed by forged nonce")
	}
	if owner.Lifetime != 300 || owner.ExternalPort != 45000 {
		t.Errorf("owner mapping mutated by attack: %+v", owner)
	}

	deleteResponse := server.HandleMessage(mapRequest("10.0.0.10", ownerNonce, 17, 8080, 45000, 0))
	if deleteResponse.ResultCode != pcp.ResultSuccess || deleteResponse.Lifetime != 0 {
		t.Fatalf("owner delete response = code:%s lifetime:%d", deleteResponse.ResultCode, deleteResponse.Lifetime)
	}
	if _, ok := server.Table().Get(ownerKey); ok {
		t.Fatal("owner mapping still exists after authenticated deletion")
	}
}

func TestLifetimeZeroDeleteModes(t *testing.T) {
	server, _ := newTestServer(t, time.Unix(1700000000, 0))
	exactNonce := testNonce(1)
	otherNonce := testNonce(2)
	wildcardNonce := testNonce(3)
	dmzNonce := testNonce(4)

	if response := server.HandleMessage(mapRequest("10.0.0.1", exactNonce, 17, 8080, 45001, 60)); response.ResultCode != pcp.ResultSuccess {
		t.Fatalf("exact create: %s", response.ResultCode)
	}
	otherRequest := pcp.NewMapRequest(ipv4("10.0.0.2"), otherNonce, 6, 9090, 45002, 60)
	if response := server.HandleMessage(otherRequest); response.ResultCode != pcp.ResultSuccess {
		t.Fatalf("other create: %s", response.ResultCode)
	}

	deleteExact := mapRequest("10.0.0.1", exactNonce, 17, 8080, 45001, 0)
	response := server.HandleMessage(deleteExact)
	if response.ResultCode != pcp.ResultSuccess || response.Lifetime != 0 {
		t.Fatalf("exact delete = %s lifetime %d", response.ResultCode, response.Lifetime)
	}
	if _, ok := server.Table().Get(pcp.Key{
		InternalAddr: ipv4("10.0.0.1"), Protocol: 17, InternalPort: 8080, Nonce: exactNonce,
	}); ok {
		t.Error("exact mapping was not deleted")
	}
	if _, ok := server.Table().Get(pcp.Key{
		InternalAddr: ipv4("10.0.0.2"), Protocol: 6, InternalPort: 9090, Nonce: otherNonce,
	}); !ok {
		t.Error("unrelated mapping was deleted")
	}

	wildcardRequest := mapRequest("10.0.0.1", wildcardNonce, 17, 0, 41000, 60)
	if response := server.HandleMessage(wildcardRequest); response.ResultCode != pcp.ResultSuccess {
		t.Fatalf("wildcard create: %s", response.ResultCode)
	}
	badWildcardDelete := mapRequest("10.0.0.1", testNonce(88), 17, 0, 0, 0)
	if response := server.HandleMessage(badWildcardDelete); response.ResultCode != pcp.ResultNotAuthorized {
		t.Errorf("wildcard wrong nonce delete = %s, want NOT_AUTHORIZED", response.ResultCode)
	}
	wildcardDelete := mapRequest("10.0.0.1", wildcardNonce, 17, 0, 0, 0)
	if response := server.HandleMessage(wildcardDelete); response.ResultCode != pcp.ResultSuccess {
		t.Errorf("wildcard delete = %s", response.ResultCode)
	}

	dmzRequest := mapRequest("10.0.0.1", dmzNonce, 0, 0, 0, 60)
	if response := server.HandleMessage(dmzRequest); response.ResultCode != pcp.ResultSuccess {
		t.Fatalf("DMZ create: %s", response.ResultCode)
	}
	dmzDelete := mapRequest("10.0.0.1", dmzNonce, 0, 0, 0, 0)
	if response := server.HandleMessage(dmzDelete); response.ResultCode != pcp.ResultSuccess {
		t.Errorf("DMZ delete = %s", response.ResultCode)
	}

	invalidDelete := mapRequest("10.0.0.1", testNonce(5), 0, 1234, 0, 0)
	if response := server.HandleMessage(invalidDelete); response.ResultCode != pcp.ResultMalformedRequest {
		t.Errorf("protocol=0/port!=0 delete = %s, want MALFORMED_REQUEST", response.ResultCode)
	}

	ghostDelete := mapRequest("10.0.0.9", testNonce(6), 17, 9999, 0, 0)
	if response := server.HandleMessage(ghostDelete); response.ResultCode != pcp.ResultSuccess {
		t.Errorf("idempotent missing delete = %s, want SUCCESS", response.ResultCode)
	}
}

func TestTableDeleteClientBulk(t *testing.T) {
	table := pcp.NewTable()
	client := ipv4("10.0.0.7")
	external := ipv4("203.0.113.10")
	for i := uint16(1); i <= 3; i++ {
		table.Upsert(&pcp.Mapping{
			Key:          pcp.Key{InternalAddr: client, Protocol: 17, InternalPort: 1000 + i, Nonce: testNonce(byte(i))},
			Opcode:       pcp.OpMap,
			ExternalAddr: external,
			ExternalPort: 40000 + i,
		})
	}
	if count := table.DeleteClient(client); count != 3 {
		t.Fatalf("DeleteClient removed %d, want 3", count)
	}
	if table.Len() != 0 {
		t.Fatalf("table length = %d, want 0", table.Len())
	}
}

func TestFilterAllowlist(t *testing.T) {
	server, _ := newTestServer(t, time.Unix(1700000000, 0))
	nonce := testNonce(20)
	options := []pcp.Option{
		pcp.NewFilterOption(ipv4("203.0.113.5"), 5000),
		pcp.NewFilterOption(ipv4("198.51.100.7"), 6000),
	}
	request := mapRequest("10.0.0.1", nonce, 17, 8080, 46000, 300, options...)
	response := server.HandleMessage(request)
	if response.ResultCode != pcp.ResultSuccess {
		t.Fatalf("filtered MAP failed: %s", response.ResultCode)
	}
	if len(response.Options) != 2 {
		t.Fatalf("response options = %d, want echoed FILTER entries", len(response.Options))
	}

	mapping, ok := server.Table().Get(pcp.Key{
		InternalAddr: ipv4("10.0.0.1"), Protocol: 17, InternalPort: 8080, Nonce: nonce,
	})
	if !ok || len(mapping.Filters) != 2 {
		t.Fatalf("stored filters = %+v ok=%v", mapping.Filters, ok)
	}

	cases := []struct {
		remote string
		port   uint16
		allow  bool
	}{
		{"203.0.113.5", 5000, true},
		{"198.51.100.7", 6000, true},
		{"203.0.113.5", 5001, false},
		{"203.0.113.6", 5000, false},
		{"198.51.100.8", 6000, false},
		{"8.8.8.8", 53, false},
	}
	for _, tc := range cases {
		_, allowed := server.Table().LookupTraffic(ipv4("10.0.0.1"), 17, 8080, ipv4(tc.remote), tc.port)
		if allowed != tc.allow {
			t.Errorf("traffic from %s:%d allowed=%v, want %v", tc.remote, tc.port, allowed, tc.allow)
		}
	}

	openNonce := testNonce(21)
	openRequest := mapRequest("10.0.0.2", openNonce, 17, 8080, 46001, 300)
	if response := server.HandleMessage(openRequest); response.ResultCode != pcp.ResultSuccess {
		t.Fatalf("open MAP failed: %s", response.ResultCode)
	}
	if _, allowed := server.Table().LookupTraffic(ipv4("10.0.0.2"), 17, 8080, ipv4("8.8.8.8"), 12345); !allowed {
		t.Error("unfiltered MAP mapping rejected arbitrary remote traffic")
	}
}

func TestPeerMappingSemanticsAndImplicitPreferFailure(t *testing.T) {
	server, _ := newTestServer(t, time.Unix(1700000000, 0))
	peerNonce := testNonce(30)
	peerRequest := pcp.NewPeerRequest(
		ipv4("10.0.0.1"), peerNonce, 17, 8080, 46000, 5000, ipv4("203.0.113.9"), 300,
	)
	response := server.HandleMessage(peerRequest)
	if response.ResultCode != pcp.ResultSuccess {
		t.Fatalf("PEER create failed: %s", response.ResultCode)
	}
	if response.RemotePort != 5000 || response.RemoteIP != ipv4("203.0.113.9") {
		t.Fatalf("PEER response remote = %s:%d", response.RemoteIP, response.RemotePort)
	}
	mapping, ok := server.Table().Get(pcp.Key{
		InternalAddr: ipv4("10.0.0.1"), Protocol: 17, InternalPort: 8080, Nonce: peerNonce,
	})
	if !ok {
		t.Fatal("PEER mapping missing")
	}
	if !mapping.AllowsRemote(ipv4("203.0.113.9"), 5000) {
		t.Error("PEER allowed its configured remote endpoint")
	}
	if mapping.AllowsRemote(ipv4("203.0.113.9"), 5001) {
		t.Error("PEER allowed wrong remote port")
	}
	if mapping.AllowsRemote(ipv4("203.0.113.10"), 5000) {
		t.Error("PEER allowed wrong remote IP")
	}

	ownerNonce := testNonce(31)
	owner := mapRequest("10.0.0.2", ownerNonce, 17, 8081, 47000, 300)
	if response := server.HandleMessage(owner); response.ResultCode != pcp.ResultSuccess {
		t.Fatalf("port owner create: %s", response.ResultCode)
	}
	contendingPeer := pcp.NewPeerRequest(
		ipv4("10.0.0.3"), testNonce(32), 17, 8082, 47000, 6000, ipv4("203.0.113.11"), 300,
	)
	if response := server.HandleMessage(contendingPeer); response.ResultCode != pcp.ResultCannotProvideExternal {
		t.Errorf("contended PEER = %s, want CANNOT_PROVIDE_EXTERNAL", response.ResultCode)
	}
}

func TestEpochResetTriggersFastResync(t *testing.T) {
	clock := &fakeClock{now: time.Unix(1700000000, 0)}
	config := pcp.DefaultConfig()
	config.Now = clock.Now
	config.ExternalAddress = ipv4("203.0.113.10")
	server := pcp.NewServer(config)
	client := pcp.NewClientSession()

	nonce := testNonce(40)
	request := mapRequest("10.0.0.1", nonce, 17, 8080, 45000, 300)
	client.Remember(request)

	clock.now = clock.now.Add(105 * time.Second)
	response := server.HandleMessage(request)
	if response.ResultCode != pcp.ResultSuccess {
		t.Fatalf("initial MAP failed: %s", response.ResultCode)
	}
	if response.EpochTime != 105 {
		t.Fatalf("epoch = %d, want 105", response.EpochTime)
	}
	if client.Observe(response) {
		t.Fatal("normal increasing epoch triggered resync")
	}

	announce := server.Restart()
	if !announce.Response || announce.Opcode != pcp.OpAnnounce || announce.ResultCode != pcp.ResultSuccess {
		t.Fatalf("bad restart announce: %+v", announce)
	}
	if announce.EpochTime != 0 {
		t.Fatalf("restart epoch = %d, want 0", announce.EpochTime)
	}
	announcePacket, err := announce.Encode()
	if err != nil {
		t.Fatalf("announce Encode: %v", err)
	}
	if len(announcePacket) != pcp.HeaderSize {
		t.Fatalf("ANNOUNCE packet length = %d, want %d", len(announcePacket), pcp.HeaderSize)
	}
	if announcePacket[1] != 0x80 {
		t.Errorf("ANNOUNCE opcode byte = %#02x, want 0x80 (R=1, Opcode=0)", announcePacket[1])
	}
	if got := binary.BigEndian.Uint32(announcePacket[8:12]); got != 0 {
		t.Errorf("ANNOUNCE Epoch = %d, want 0", got)
	}
	decodedAnnounce, err := pcp.Decode(announcePacket)
	if err != nil {
		t.Fatalf("Decode ANNOUNCE: %v", err)
	}
	if !decodedAnnounce.Response || decodedAnnounce.Opcode != pcp.OpAnnounce || decodedAnnounce.EpochTime != 0 {
		t.Fatalf("decoded ANNOUNCE = %+v", decodedAnnounce)
	}
	if server.Table().Len() != 0 {
		t.Fatal("restart did not clear mapping table")
	}
	if !client.Observe(announce) {
		t.Fatal("epoch backward jump did not trigger client resync")
	}

	resyncRequests := client.ResyncRequests()
	if len(resyncRequests) != 1 {
		t.Fatalf("resync requests = %d, want 1", len(resyncRequests))
	}
	resync := resyncRequests[0]
	if resync.Nonce != nonce || resync.ClientIP != ipv4("10.0.0.1") || resync.InternalPort != 8080 {
		t.Fatalf("resync lost ownership fields: %+v", resync)
	}
	if resync.ExternalPort != 45000 || resync.ExternalIP != ipv4("203.0.113.10") {
		t.Fatalf("resync did not reuse assigned endpoint: %s:%d", resync.ExternalIP, resync.ExternalPort)
	}

	resyncResponse := server.HandleMessage(resync)
	if resyncResponse.ResultCode != pcp.ResultSuccess {
		t.Fatalf("fast resync failed: %s", resyncResponse.ResultCode)
	}
	if resyncResponse.EpochTime != 0 {
		t.Errorf("post-restart epoch = %d, want 0", resyncResponse.EpochTime)
	}
	if resyncResponse.ExternalPort != 45000 {
		t.Errorf("resync assigned port = %d, want restored 45000", resyncResponse.ExternalPort)
	}
	if _, ok := server.Table().Get(pcp.Key{
		InternalAddr: ipv4("10.0.0.1"), Protocol: 17, InternalPort: 8080, Nonce: nonce,
	}); !ok {
		t.Fatal("mapping was not restored after epoch reset")
	}
	if client.Observe(resyncResponse) {
		t.Fatal("successful resync response triggered another reset")
	}
}

func TestHandlePacketErrorAndVersionHandling(t *testing.T) {
	server, _ := newTestServer(t, time.Unix(1700000000, 0))
	request := mapRequest("10.0.0.1", testNonce(50), 17, 8080, 45000, 300)
	packet, err := request.Encode()
	if err != nil {
		t.Fatal(err)
	}

	responsePacket, err := server.HandlePacket(packet)
	if err != nil {
		t.Fatalf("HandlePacket: %v", err)
	}
	response, err := pcp.Decode(responsePacket)
	if err != nil {
		t.Fatalf("Decode response: %v", err)
	}
	if response.ResultCode != pcp.ResultSuccess || response.Nonce != request.Nonce {
		t.Fatalf("packet response = code:%s nonce:%s", response.ResultCode, response.Nonce)
	}

	shortResponsePacket, err := server.HandlePacket([]byte{2, 1, 0})
	if err != nil {
		t.Fatalf("short HandlePacket: %v", err)
	}
	shortResponse, err := pcp.Decode(shortResponsePacket)
	if err != nil {
		t.Fatalf("Decode error response: %v", err)
	}
	if shortResponse.ResultCode != pcp.ResultMalformedRequest {
		t.Errorf("short packet code = %s, want MALFORMED_REQUEST", shortResponse.ResultCode)
	}

	oldVersionPacket := append([]byte(nil), packet...)
	oldVersionPacket[0] = 1
	oldVersionResponsePacket, err := server.HandlePacket(oldVersionPacket)
	if err != nil {
		t.Fatalf("old version HandlePacket: %v", err)
	}
	oldVersionResponse, err := pcp.Decode(oldVersionResponsePacket)
	if err != nil {
		t.Fatalf("Decode version response: %v", err)
	}
	if oldVersionResponse.ResultCode != pcp.ResultUnsuppVersion {
		t.Errorf("version 1 code = %s, want UNSUPP_VERSION", oldVersionResponse.ResultCode)
	}
}

func TestUnknownAndMalformedOptions(t *testing.T) {
	server, _ := newTestServer(t, time.Unix(1700000000, 0))

	mandatoryUnknown := mapRequest("10.0.0.1", testNonce(60), 17, 8080, 45000, 300,
		pcp.Option{Code: 99, Data: []byte("mandatory")},
	)
	if response := server.HandleMessage(mandatoryUnknown); response.ResultCode != pcp.ResultUnsuppOption {
		t.Errorf("mandatory unknown option = %s, want UNSUPP_OPTION", response.ResultCode)
	}

	optionalUnknown := mapRequest("10.0.0.1", testNonce(61), 17, 8081, 45001, 300,
		pcp.Option{Code: 100, Optional: true, Data: []byte{1, 2, 3}},
	)
	if response := server.HandleMessage(optionalUnknown); response.ResultCode != pcp.ResultSuccess {
		t.Errorf("optional unknown option result = %s, want SUCCESS", response.ResultCode)
	}

	malformedFilter := mapRequest("10.0.0.1", testNonce(62), 17, 8082, 45002, 300,
		pcp.Option{Code: pcp.OptionFilter, Data: []byte("too-short")},
	)
	if response := server.HandleMessage(malformedFilter); response.ResultCode != pcp.ResultMalformedOption {
		t.Errorf("malformed FILTER = %s, want MALFORMED_OPTION", response.ResultCode)
	}
}

func TestServerConcurrentMappings(t *testing.T) {
	server, _ := newTestServer(t, time.Unix(1700000000, 0))
	var waitGroup sync.WaitGroup
	for i := 0; i < 20; i++ {
		waitGroup.Add(1)
		go func(i int) {
			defer waitGroup.Done()
			nonce := testNonce(byte(i + 1))
			request := mapRequest("10.1.0."+strconv.Itoa(i), nonce, 17, uint16(7000+i), uint16(50000+i), 300)
			response := server.HandleMessage(request)
			if response.ResultCode != pcp.ResultSuccess {
				t.Errorf("concurrent mapping %d failed: %s", i, response.ResultCode)
			}
		}(i)
	}
	waitGroup.Wait()
	if length := server.Table().Len(); length != 20 {
		t.Fatalf("concurrent table length = %d, want 20", length)
	}
}

func TestMappingExpiryRemovesInactiveEntries(t *testing.T) {
	clock := &fakeClock{now: time.Unix(1700000000, 0)}
	table := pcp.NewTableWithClock(clock.Now)
	client := ipv4("10.0.0.8")
	external := ipv4("203.0.113.10")
	expiredKey := pcp.Key{InternalAddr: client, Protocol: 17, InternalPort: 8080, Nonce: testNonce(70)}
	activeKey := pcp.Key{InternalAddr: client, Protocol: 17, InternalPort: 8081, Nonce: testNonce(71)}
	table.Upsert(&pcp.Mapping{
		Key:          expiredKey,
		Opcode:       pcp.OpMap,
		ExternalAddr: external,
		ExternalPort: 48000,
		CreatedAt:    clock.now,
		UpdatedAt:    clock.now,
		ExpiresAt:    clock.now.Add(time.Second),
	})
	table.Upsert(&pcp.Mapping{
		Key:          activeKey,
		Opcode:       pcp.OpMap,
		ExternalAddr: external,
		ExternalPort: 48001,
		CreatedAt:    clock.now,
		UpdatedAt:    clock.now,
		ExpiresAt:    clock.now.Add(time.Hour),
	})

	clock.now = clock.now.Add(2 * time.Second)
	expired := table.Expire(clock.now)
	if len(expired) != 1 || expired[0].Key != expiredKey {
		t.Fatalf("expired entries = %+v", expired)
	}
	if table.Len() != 1 {
		t.Fatalf("table length after expiry = %d, want 1", table.Len())
	}
	if _, ok := table.Get(expiredKey); ok {
		t.Error("expired mapping still retrievable")
	}
	if _, ok := table.Get(activeKey); !ok {
		t.Error("active mapping removed by expiry")
	}
	if _, allowed := table.LookupTraffic(client, 17, 8080, ipv4("203.0.113.9"), 1234); allowed {
		t.Error("traffic matched an expired mapping")
	}
}
