package dhcpv6

import (
	"errors"
	"net/netip"
	"testing"
	"time"
)

type fakeClock struct {
	now time.Time
}

func (c *fakeClock) Now() time.Time {
	return c.now
}

func (c *fakeClock) Advance(duration time.Duration) {
	c.now = c.now.Add(duration)
}

var (
	testServerDUID = []byte{0, 2, 0, 1, 0xde, 0xad, 0xbe, 0xef}
	testHostPrefix = netip.MustParsePrefix("2001:db8:1::/64")
	testPDPrefix   = netip.MustParsePrefix("2001:db8:abcd::/48")
)

func newTestServer(t *testing.T) (*Server, *fakeClock) {
	t.Helper()
	clock := &fakeClock{now: time.Unix(1700000000, 0).UTC()}
	server, err := NewServer(ServerConfig{
		ServerDUID:          testServerDUID,
		RapidCommit:         true,
		PreferredLifetime:   600,
		ValidLifetime:       1200,
		T1:                  300,
		T2:                  450,
		DeclineQuarantine:   30 * time.Second,
		OfferLifetime:       30 * time.Second,
		DefaultPrefixLength: 64,
		AddressPools: []AddressPoolConfig{{
			Name:   "hosts",
			Prefix: testHostPrefix,
		}},
		PrefixPools: []PrefixPoolConfig{{
			Name:   "pd",
			Prefix: testPDPrefix,
		}},
		LinkPrefixes: []netip.Prefix{testHostPrefix},
		Clock:        clock.Now,
	})
	if err != nil {
		t.Fatal(err)
	}
	return server, clock
}

func testClient(seed byte) []byte {
	return []byte{0, 3, 0, 1, 0, 0, 0, 0, 0, 0, 0, seed}
}

func baseClientMessage(messageType MessageType, transactionID TransactionID, duid []byte) *Message {
	return &Message{
		Type:          messageType,
		TransactionID: transactionID,
		Options:       Options{NewClientIDOption(duid)},
	}
}

func addServerID(message *Message, duid []byte) {
	message.Options.Add(NewServerIDOption(duid))
}

func addIANA(t *testing.T, message *Message, iaid uint32, addresses ...netip.Addr) {
	t.Helper()
	ia := IANA{IAID: iaid}
	for _, address := range addresses {
		ia.Addresses = append(ia.Addresses, IAAddress{Address: address})
	}
	option, err := EncodeIANA(ia)
	if err != nil {
		t.Fatal(err)
	}
	message.Options.Add(option)
}

func addIAPD(t *testing.T, message *Message, iaid uint32, prefixes ...netip.Prefix) {
	t.Helper()
	ia := IAPD{IAID: iaid}
	for _, prefix := range prefixes {
		ia.Prefixes = append(ia.Prefixes, IAPrefix{Prefix: prefix})
	}
	option, err := EncodeIAPD(ia)
	if err != nil {
		t.Fatal(err)
	}
	message.Options.Add(option)
}

func decodeIANA(t *testing.T, message *Message) IANA {
	t.Helper()
	option, ok := message.Option(OptionIANA)
	if !ok {
		t.Fatal("reply has no IA_NA")
	}
	ia, err := DecodeIANAOption(option)
	if err != nil {
		t.Fatal(err)
	}
	return ia
}

func decodeIAPD(t *testing.T, message *Message) IAPD {
	t.Helper()
	option, ok := message.Option(OptionIAPD)
	if !ok {
		t.Fatal("reply has no IA_PD")
	}
	ia, err := DecodeIAPDOption(option)
	if err != nil {
		t.Fatal(err)
	}
	return ia
}

func replyStatus(t *testing.T, message *Message) Status {
	t.Helper()
	option, ok := message.Option(OptionStatusCode)
	if !ok {
		t.Fatal("reply has no top-level status")
	}
	status, err := ParseStatusOption(option)
	if err != nil {
		t.Fatal(err)
	}
	return status
}

func TestFourMessageExchangeAndServerIDValidation(t *testing.T) {
	server, _ := newTestServer(t)
	duid := testClient(1)
	addressHint := netip.MustParseAddr("2001:db8:1::42")
	prefixHint := netip.MustParsePrefix("2001:db8:abcd:ab00::/56")

	solicit := baseClientMessage(MessageSolicit, 0x010203, duid)
	addIANA(t, solicit, 10, addressHint)
	addIAPD(t, solicit, 11, prefixHint)
	advertise, err := server.Handle(solicit)
	if err != nil {
		t.Fatal(err)
	}
	if advertise.Type != MessageAdvertise {
		t.Fatalf("expected Advertise, got %s", advertise.Type)
	}
	if _, ok := server.Binding(duid, 10); ok {
		t.Fatal("Advertise must not create a committed binding")
	}
	advertisedNA := decodeIANA(t, advertise)
	advertisedPD := decodeIAPD(t, advertise)
	if len(advertisedNA.Addresses) != 1 || advertisedNA.Addresses[0].Address != addressHint {
		t.Fatalf("unexpected advertised address: %#v", advertisedNA.Addresses)
	}
	if len(advertisedPD.Prefixes) != 1 || advertisedPD.Prefixes[0].Prefix != prefixHint {
		t.Fatalf("unexpected advertised prefix: %#v", advertisedPD.Prefixes)
	}
	if advertisedNA.T1 != 300 || advertisedNA.T2 != 450 {
		t.Fatalf("unexpected IA_NA timers: %#v", advertisedNA)
	}

	request := baseClientMessage(MessageRequest, 0x010204, duid)
	addServerID(request, testServerDUID)
	addIANA(t, request, 10, addressHint)
	addIAPD(t, request, 11, prefixHint)
	reply, err := server.Handle(request)
	if err != nil {
		t.Fatal(err)
	}
	if reply.Type != MessageReply {
		t.Fatalf("expected Reply, got %s", reply.Type)
	}
	binding, ok := server.Binding(duid, 10)
	if !ok {
		t.Fatal("Request did not commit the address binding")
	}
	if len(binding.Addresses) != 1 || binding.Addresses[0].Address != addressHint {
		t.Fatalf("unexpected committed address: %#v", binding.Addresses)
	}
	prefixBinding, ok := server.Binding(duid, 11)
	if !ok {
		t.Fatal("Request did not commit the prefix binding")
	}
	if len(prefixBinding.Prefixes) != 1 || prefixBinding.Prefixes[0].Prefix != prefixHint {
		t.Fatalf("unexpected committed prefix: %#v", prefixBinding.Prefixes)
	}

	badServer := baseClientMessage(MessageRequest, 0x010205, duid)
	addServerID(badServer, []byte{9, 9, 9})
	addIANA(t, badServer, 10, addressHint)
	if _, err := server.Handle(badServer); !errors.Is(err, ErrServerIDMismatch) {
		t.Fatalf("expected Server Identifier mismatch, got %v", err)
	}

	solicitWithServer := baseClientMessage(MessageSolicit, 0x010206, duid)
	addServerID(solicitWithServer, testServerDUID)
	addIANA(t, solicitWithServer, 12)
	if _, err := server.Handle(solicitWithServer); !errors.Is(err, ErrUnexpectedServerID) {
		t.Fatalf("expected unexpected Server Identifier error, got %v", err)
	}
}

func TestRapidCommitAtomicallyCommitsBothIAs(t *testing.T) {
	server, _ := newTestServer(t)
	duid := testClient(2)
	addressHint := netip.MustParseAddr("2001:db8:1::50")
	prefixHint := netip.MustParsePrefix("2001:db8:abcd:5000::/56")

	solicit := baseClientMessage(MessageSolicit, 0x020202, duid)
	solicit.Options.Add(NewRapidCommitOption())
	addIANA(t, solicit, 20, addressHint)
	addIAPD(t, solicit, 21, prefixHint)
	reply, err := server.Handle(solicit)
	if err != nil {
		t.Fatal(err)
	}
	if reply.Type != MessageReply {
		t.Fatalf("Rapid Commit should return Reply, got %s", reply.Type)
	}
	rapid, err := reply.HasRapidCommit()
	if err != nil || !rapid {
		t.Fatalf("reply missing Rapid Commit: %v %v", rapid, err)
	}
	binding, ok := server.Binding(duid, 20)
	if !ok {
		t.Fatal("Rapid Commit did not create binding")
	}
	prefixBinding, ok := server.Binding(duid, 21)
	if !ok {
		t.Fatal("Rapid Commit did not create prefix binding")
	}
	if len(binding.Addresses) != 1 || len(prefixBinding.Prefixes) != 1 {
		t.Fatalf("Rapid Commit was not atomic: %#v %#v", binding, prefixBinding)
	}
	if binding.Addresses[0].Address != addressHint || prefixBinding.Prefixes[0].Prefix != prefixHint {
		t.Fatalf("Rapid Commit changed requested resources: %#v %#v", binding, prefixBinding)
	}
	if err := ValidateLifetimes(binding.Addresses[0].PreferredLifetime, binding.Addresses[0].ValidLifetime,
		binding.Addresses[0].T1, binding.Addresses[0].T2); err != nil {
		t.Fatalf("invalid committed lifetimes: %v", err)
	}
}

func TestOfferReservationAndDirectRequest(t *testing.T) {
	server, _ := newTestServer(t)
	duidA := testClient(11)
	duidB := testClient(12)
	addressHint := netip.MustParseAddr("2001:db8:1::b0")
	prefixHint := netip.MustParsePrefix("2001:db8:abcd:ab00::/56")

	solicit := baseClientMessage(MessageSolicit, 0x020303, duidA)
	addIANA(t, solicit, 70, addressHint)
	addIAPD(t, solicit, 71, prefixHint)
	first, err := server.Handle(solicit)
	if err != nil {
		t.Fatal(err)
	}
	firstAddress := decodeIANA(t, first).Addresses[0].Address
	firstPrefix := decodeIAPD(t, first).Prefixes[0].Prefix
	if firstAddress != addressHint || firstPrefix != prefixHint {
		t.Fatalf("offer did not honor hints: %s %s", firstAddress, firstPrefix)
	}

	repeat := baseClientMessage(MessageSolicit, 0x020304, duidA)
	addIANA(t, repeat, 70, addressHint)
	addIAPD(t, repeat, 71, prefixHint)
	repeated, err := server.Handle(repeat)
	if err != nil {
		t.Fatal(err)
	}
	if got := decodeIANA(t, repeated).Addresses[0].Address; got != firstAddress {
		t.Fatalf("repeated Solicit changed the offer: %s", got)
	}
	if got := decodeIAPD(t, repeated).Prefixes[0].Prefix; got != firstPrefix {
		t.Fatalf("repeated Solicit changed the prefix offer: %s", got)
	}

	other := baseClientMessage(MessageSolicit, 0x020305, duidB)
	addIANA(t, other, 72, addressHint)
	addIAPD(t, other, 73, prefixHint)
	otherReply, err := server.Handle(other)
	if err != nil {
		t.Fatal(err)
	}
	if got := decodeIANA(t, otherReply).Addresses[0].Address; got == firstAddress {
		t.Fatal("offered address was not reserved for its client")
	}
	if got := decodeIAPD(t, otherReply).Prefixes[0].Prefix; got == firstPrefix {
		t.Fatal("offered prefix was not reserved for its client")
	}

	directDUID := testClient(13)
	direct := baseClientMessage(MessageRequest, 0x020306, directDUID)
	addServerID(direct, testServerDUID)
	addIANA(t, direct, 74, netip.MustParseAddr("2001:db8:1::c0"))
	addIAPD(t, direct, 75, netip.MustParsePrefix("2001:db8:abcd:c000::/56"))
	wire, err := direct.MarshalBinary()
	if err != nil {
		t.Fatal(err)
	}
	directReply, err := server.HandleMessage(wire)
	if err != nil {
		t.Fatal(err)
	}
	if directReply.Type != MessageReply {
		t.Fatalf("direct Request did not return Reply: %s", directReply.Type)
	}
	if _, ok := server.Binding(directDUID, 74); !ok {
		t.Fatal("direct Request did not commit address")
	}
	if _, ok := server.Binding(directDUID, 75); !ok {
		t.Fatal("direct Request did not commit prefix")
	}
}

func TestRenewAndRebindGracefulDeprecation(t *testing.T) {
	server, clock := newTestServer(t)

	addressDUID := testClient(3)
	addressHint := netip.MustParseAddr("2001:db8:1::60")
	acquireRapidNA(t, server, addressDUID, 30, addressHint)
	if err := server.SetLinkPrefixes([]netip.Prefix{netip.MustParsePrefix("2001:db8:ffff::/64")}); err != nil {
		t.Fatal(err)
	}
	renew := baseClientMessage(MessageRenew, 0x030301, addressDUID)
	addServerID(renew, testServerDUID)
	addIANA(t, renew, 30, addressHint)
	renewReply, err := server.Handle(renew)
	if err != nil {
		t.Fatal(err)
	}
	renewedNA := decodeIANA(t, renewReply)
	if len(renewedNA.Addresses) != 1 {
		t.Fatalf("expected zero-lifetime address, got %#v", renewedNA.Addresses)
	}
	if renewedNA.Addresses[0].Address != addressHint ||
		renewedNA.Addresses[0].PreferredLifetime != 0 ||
		renewedNA.Addresses[0].ValidLifetime != 0 {
		t.Fatalf("migrated address was not deprecated: %#v", renewedNA.Addresses[0])
	}
	if _, ok := server.Binding(addressDUID, 30); ok {
		t.Fatal("invalid migrated address remained bound")
	}
	if state := server.AddressPool("hosts").State(addressHint); state != AddressFree {
		t.Fatalf("migrated address was not released: %v", state)
	}

	prefixDUID := testClient(4)
	prefixHint := netip.MustParsePrefix("2001:db8:abcd:6000::/56")
	acquireRapidPD(t, server, prefixDUID, 31, prefixHint)
	if !server.RemovePrefixPool("pd") {
		t.Fatal("failed to remove prefix pool")
	}
	rebind := baseClientMessage(MessageRebind, 0x030302, prefixDUID)
	addIAPD(t, rebind, 31, prefixHint)
	rebindReply, err := server.Handle(rebind)
	if err != nil {
		t.Fatal(err)
	}
	reboundPD := decodeIAPD(t, rebindReply)
	if len(reboundPD.Prefixes) != 1 ||
		reboundPD.Prefixes[0].Prefix != prefixHint ||
		reboundPD.Prefixes[0].PreferredLifetime != 0 ||
		reboundPD.Prefixes[0].ValidLifetime != 0 {
		t.Fatalf("migrated prefix was not deprecated: %#v", reboundPD.Prefixes)
	}
	if _, ok := server.Binding(prefixDUID, 31); ok {
		t.Fatal("invalid migrated prefix remained bound")
	}
	replacementPD, err := NewPrefixPool("pd", testPDPrefix)
	if err != nil {
		t.Fatal(err)
	}
	if err := server.AddPrefixPool(replacementPD); err != nil {
		t.Fatal(err)
	}

	if err := server.SetLinkPrefixes([]netip.Prefix{testHostPrefix}); err != nil {
		t.Fatal(err)
	}
	activeDUID := testClient(5)
	activeAddress := netip.MustParseAddr("2001:db8:1::70")
	activePrefix := netip.MustParsePrefix("2001:db8:abcd:7000::/56")
	acquireRapidNA(t, server, activeDUID, 32, activeAddress)
	pdAcquireReply := acquireRapidPD(t, server, activeDUID, 33, activePrefix)
	if ia := decodeIAPD(t, pdAcquireReply); len(ia.Prefixes) != 1 || ia.Prefixes[0].Prefix != activePrefix {
		t.Fatalf("active prefix was not assigned: %#v", ia.Prefixes)
	}
	before, ok := server.Binding(activeDUID, 32)
	if !ok {
		t.Fatal("missing active binding")
	}
	pdBefore, ok := server.Binding(activeDUID, 33)
	if !ok {
		t.Fatal("missing active prefix binding")
	}
	clock.Advance(30 * time.Second)
	refresh := baseClientMessage(MessageRenew, 0x030303, activeDUID)
	addServerID(refresh, testServerDUID)
	addIANA(t, refresh, 32, activeAddress)
	addIAPD(t, refresh, 33, activePrefix)
	refreshReply, err := server.Handle(refresh)
	if err != nil {
		t.Fatal(err)
	}
	refreshedNA := decodeIANA(t, refreshReply)
	if len(refreshedNA.Addresses) != 1 ||
		refreshedNA.Addresses[0].PreferredLifetime != 600 ||
		refreshedNA.Addresses[0].ValidLifetime != 1200 {
		t.Fatalf("valid address was not renewed: %#v", refreshedNA.Addresses)
	}
	after, _ := server.Binding(activeDUID, 32)
	if !after.Addresses[0].ExpiresAt.After(before.Addresses[0].ExpiresAt) {
		t.Fatal("renew did not extend lease expiration")
	}
	if !after.UpdatedAt.Equal(clock.Now()) {
		t.Fatalf("renew did not update timestamp: %v", after.UpdatedAt)
	}
	refreshedPD := decodeIAPD(t, refreshReply)
	if len(refreshedPD.Prefixes) != 1 || refreshedPD.Prefixes[0].PreferredLifetime != 600 ||
		refreshedPD.Prefixes[0].ValidLifetime != 1200 {
		t.Fatalf("valid prefix was not renewed: %#v", refreshedPD.Prefixes)
	}
	pdAfter, _ := server.Binding(activeDUID, 33)
	if !pdAfter.Prefixes[0].ExpiresAt.After(pdBefore.Prefixes[0].ExpiresAt) {
		t.Fatal("renew did not extend prefix expiration")
	}

	unknown := netip.MustParseAddr("2001:db8:1::71")
	mixed := baseClientMessage(MessageRenew, 0x030304, activeDUID)
	addServerID(mixed, testServerDUID)
	addIANA(t, mixed, 32, activeAddress, unknown)
	mixedReply, err := server.Handle(mixed)
	if err != nil {
		t.Fatal(err)
	}
	mixedIA := decodeIANA(t, mixedReply)
	if mixedIA.T1 != 0 || mixedIA.T2 != 0 {
		t.Fatalf("mixed active/deprecated IA must not advertise T1/T2: %#v", mixedIA)
	}
	lifetimes := make(map[netip.Addr][2]uint32)
	for _, address := range mixedIA.Addresses {
		lifetimes[address.Address] = [2]uint32{address.PreferredLifetime, address.ValidLifetime}
	}
	if lifetimes[activeAddress] != [2]uint32{600, 1200} {
		t.Fatalf("active address lost on mixed renew: %#v", mixedIA.Addresses)
	}
	if lifetimes[unknown] != [2]uint32{0, 0} {
		t.Fatalf("unknown address was not deprecated: %#v", mixedIA.Addresses)
	}
}

func TestDeclineQuarantineBlocksReallocation(t *testing.T) {
	server, clock := newTestServer(t)
	duidA := testClient(6)
	address := netip.MustParseAddr("2001:db8:1::80")
	acquireRapidNA(t, server, duidA, 40, address)

	spoofed := baseClientMessage(MessageDecline, 0x040400, testClient(7))
	addServerID(spoofed, testServerDUID)
	addIANA(t, spoofed, 40, address)
	spoofReply, err := server.Handle(spoofed)
	if err != nil {
		t.Fatal(err)
	}
	if status := decodeIANA(t, spoofReply).Status; status == nil || status.Code != StatusNoBinding {
		t.Fatalf("wrong-client decline should be NoBinding: %#v", status)
	}
	if state := server.AddressPool("hosts").State(address); state != AddressAllocated {
		t.Fatalf("wrong-client decline changed address state: %v", state)
	}

	decline := baseClientMessage(MessageDecline, 0x040401, duidA)
	addServerID(decline, testServerDUID)
	addIANA(t, decline, 40, address)
	reply, err := server.Handle(decline)
	if err != nil {
		t.Fatal(err)
	}
	declinedIA := decodeIANA(t, reply)
	if declinedIA.Status == nil || declinedIA.Status.Code != StatusSuccess {
		t.Fatalf("decline was not accepted: %#v", declinedIA.Status)
	}
	if _, ok := server.Binding(duidA, 40); ok {
		t.Fatal("declined address remained bound")
	}
	if state := server.AddressPool("hosts").State(address); state != AddressQuarantined {
		t.Fatalf("declined address not quarantined: %v", state)
	}

	duidB := testClient(7)
	reply = acquireRapidNA(t, server, duidB, 41, address)
	other := decodeIANA(t, reply).Addresses[0].Address
	if other == address {
		t.Fatal("quarantined address was reallocated")
	}

	clock.Advance(31 * time.Second)
	server.Cleanup()
	if state := server.AddressPool("hosts").State(address); state != AddressFree {
		t.Fatalf("quarantine did not expire: %v", state)
	}
	duidC := testClient(8)
	reply = acquireRapidNA(t, server, duidC, 42, address)
	reallocated := decodeIANA(t, reply).Addresses[0].Address
	if reallocated != address {
		t.Fatalf("address was not reusable after quarantine: got %s", reallocated)
	}
}

func TestReleaseFreesAddressAndPrefix(t *testing.T) {
	server, _ := newTestServer(t)
	duid := testClient(10)
	address := netip.MustParseAddr("2001:db8:1::a0")
	prefix := netip.MustParsePrefix("2001:db8:abcd:a000::/56")
	acquireRapidNA(t, server, duid, 60, address)
	acquireRapidPD(t, server, duid, 61, prefix)

	release := baseClientMessage(MessageRelease, 0x060601, duid)
	addServerID(release, testServerDUID)
	addIANA(t, release, 60, address)
	addIAPD(t, release, 61, prefix)
	reply, err := server.Handle(release)
	if err != nil {
		t.Fatal(err)
	}
	if ia := decodeIANA(t, reply); ia.Status == nil || ia.Status.Code != StatusSuccess {
		t.Fatalf("address release failed: %#v", ia.Status)
	}
	if ia := decodeIAPD(t, reply); ia.Status == nil || ia.Status.Code != StatusSuccess {
		t.Fatalf("prefix release failed: %#v", ia.Status)
	}
	if _, ok := server.Binding(duid, 60); ok {
		t.Fatal("address binding survived release")
	}
	if _, ok := server.Binding(duid, 61); ok {
		t.Fatal("prefix binding survived release")
	}
	if state := server.AddressPool("hosts").State(address); state != AddressFree {
		t.Fatalf("released address not free: %v", state)
	}
	if state := server.PrefixPool("pd").State(prefix); state != PrefixFree {
		t.Fatalf("released prefix not free: %v", state)
	}
}

func TestConfirmIsReadOnlyAndChecksLink(t *testing.T) {
	server, clock := newTestServer(t)
	duid := testClient(9)
	address := netip.MustParseAddr("2001:db8:1::90")
	acquireRapidNA(t, server, duid, 50, address)
	before, ok := server.Binding(duid, 50)
	if !ok || len(before.Addresses) != 1 {
		t.Fatal("missing binding")
	}

	clock.Advance(10 * time.Second)
	confirm := baseClientMessage(MessageConfirm, 0x050501, duid)
	addIANA(t, confirm, 50, address)
	reply, err := server.Handle(confirm)
	if err != nil {
		t.Fatal(err)
	}
	if status := replyStatus(t, reply); status.Code != StatusSuccess {
		t.Fatalf("on-link confirm failed: %#v", status)
	}
	after, ok := server.Binding(duid, 50)
	if !ok || len(after.Addresses) != 1 {
		t.Fatal("confirm removed binding")
	}
	if !after.Addresses[0].ExpiresAt.Equal(before.Addresses[0].ExpiresAt) ||
		!after.Addresses[0].UpdatedAt.Equal(before.Addresses[0].UpdatedAt) ||
		after.Addresses[0].T1 != before.Addresses[0].T1 ||
		after.Addresses[0].T2 != before.Addresses[0].T2 {
		t.Fatal("confirm modified lease timers")
	}
	unbound := baseClientMessage(MessageConfirm, 0x050504, testClient(14))
	addIANA(t, unbound, 51, netip.MustParseAddr("2001:db8:1::91"))
	reply, err = server.Handle(unbound)
	if err != nil {
		t.Fatal(err)
	}
	if status := replyStatus(t, reply); status.Code != StatusSuccess {
		t.Fatalf("Confirm must validate link membership, not binding existence: %#v", status)
	}

	if err := server.SetLinkPrefixes([]netip.Prefix{netip.MustParsePrefix("2001:db8:fe00::/64")}); err != nil {
		t.Fatal(err)
	}
	crossLink := baseClientMessage(MessageConfirm, 0x050502, duid)
	addIANA(t, crossLink, 50, address)
	reply, err = server.Handle(crossLink)
	if err != nil {
		t.Fatal(err)
	}
	if status := replyStatus(t, reply); status.Code != StatusNotOnLink {
		t.Fatalf("cross-link confirm should be NotOnLink: %#v", status)
	}
	afterCross, _ := server.Binding(duid, 50)
	if !afterCross.Addresses[0].ExpiresAt.Equal(before.Addresses[0].ExpiresAt) {
		t.Fatal("cross-link confirm modified lease")
	}

	missing := baseClientMessage(MessageConfirm, 0x050503, duid)
	addIANA(t, missing, 50)
	reply, err = server.Handle(missing)
	if err != nil {
		t.Fatal(err)
	}
	if status := replyStatus(t, reply); status.Code != StatusNotOnLink {
		t.Fatalf("missing addresses should be NotOnLink: %#v", status)
	}
}

func TestServerConfigLifetimeValidation(t *testing.T) {
	_, err := NewServer(ServerConfig{
		ServerDUID:        testServerDUID,
		PreferredLifetime: 100,
		ValidLifetime:     90,
		T1:                10,
		T2:                20,
	})
	if !errors.Is(err, ErrInvalidLifetimes) {
		t.Fatalf("expected preferred/valid validation error, got %v", err)
	}
	_, err = NewServer(ServerConfig{
		ServerDUID:        testServerDUID,
		PreferredLifetime: 100,
		ValidLifetime:     200,
		T1:                80,
		T2:                70,
	})
	if !errors.Is(err, ErrInvalidLifetimes) {
		t.Fatalf("expected T1/T2 validation error, got %v", err)
	}
}

func acquireRapidNA(t *testing.T, server *Server, duid []byte, iaid uint32, hint netip.Addr) *Message {
	t.Helper()
	message := baseClientMessage(MessageSolicit, TransactionID(iaid), duid)
	message.Options.Add(NewRapidCommitOption())
	addIANA(t, message, iaid, hint)
	reply, err := server.Handle(message)
	if err != nil {
		t.Fatal(err)
	}
	if reply.Type != MessageReply {
		t.Fatalf("expected rapid Reply, got %s", reply.Type)
	}
	return reply
}

func acquireRapidPD(t *testing.T, server *Server, duid []byte, iaid uint32, hint netip.Prefix) *Message {
	t.Helper()
	message := baseClientMessage(MessageSolicit, TransactionID(iaid), duid)
	message.Options.Add(NewRapidCommitOption())
	addIAPD(t, message, iaid, hint)
	reply, err := server.Handle(message)
	if err != nil {
		t.Fatal(err)
	}
	if reply.Type != MessageReply {
		t.Fatalf("expected rapid Reply, got %s", reply.Type)
	}
	return reply
}
