package ikechild_test

import (
	"errors"
	"fmt"
	"math/rand"
	"testing"

	"prescreen.local/ps-ffecf0f8fb/ikechild"
)

// Fixed deterministic SPI topology. Ranges are disjoint per endpoint so the
// final winner pair can be asserted exactly.
const (
	spiO_A     ikechild.SPI = 0x0100 // A inbound SPI of the bootstrap Child SA O
	spiO_B     ikechild.SPI = 0x0200 // B inbound SPI of O
	spiA_NEW   ikechild.SPI = 0x1101 // A chooses this for its X_A rekey exchange
	spiB_NEW   ikechild.SPI = 0x2101 // B chooses this for its X_B rekey exchange
	spiB_FOR_A ikechild.SPI = 0x2202 // B allocates this when answering X_A
	spiA_FOR_B ikechild.SPI = 0x1202 // A allocates this when answering X_B
)

// Negotiation selectors: the bootstrap policy is broad; each rekey proposes a
// narrower subset so end-to-end intersection narrowing is exercised.
var (
	tsPolicyA = ikechild.MustIPv4TS(0, "10.0.0.0", "10.0.255.255", 0, 65535)
	tsPolicyB = ikechild.MustIPv4TS(0, "10.1.0.0", "10.1.255.255", 0, 65535)

	tsXA_TSi = ikechild.MustIPv4TS(6, "10.0.1.0", "10.0.1.255", 1024, 65535)
	tsXA_TSr = ikechild.MustIPv4TS(6, "10.1.2.0", "10.1.2.255", 1024, 65535)
	tsXB_TSi = ikechild.MustIPv4TS(17, "10.1.3.0", "10.1.3.255", 0, 1000)
	tsXB_TSr = ikechild.MustIPv4TS(17, "10.0.4.0", "10.0.4.255", 0, 1000)

	nonceASmall = []byte{0x01, 0x00, 0x00}
	nonceBSmall = []byte{0x02, 0x00, 0x00}
)

type envelope struct {
	from string
	to   string
	msg  *ikechild.Message
}

type simHarness struct {
	t       *testing.T
	coords  map[string]*ikechild.Coordinator
	inboxes map[string][]*envelope
	audit   []*envelope
}

type winnerExpectation struct {
	global  string // "A" or "B": owner of the winning rekey exchange
	aLocal  ikechild.SPI
	aRemote ikechild.SPI
	bLocal  ikechild.SPI
	bRemote ikechild.SPI
	gone    []ikechild.SPI
}

var winnerA = winnerExpectation{
	global:  "A",
	aLocal:  spiA_NEW,
	aRemote: spiB_FOR_A,
	bLocal:  spiB_FOR_A,
	bRemote: spiA_NEW,
	gone:    []ikechild.SPI{spiO_A, spiO_B, spiB_NEW, spiA_FOR_B},
}

var winnerB = winnerExpectation{
	global:  "B",
	aLocal:  spiA_FOR_B,
	aRemote: spiB_NEW,
	bLocal:  spiB_NEW,
	bRemote: spiA_FOR_B,
	gone:    []ikechild.SPI{spiO_A, spiO_B, spiA_NEW, spiB_FOR_A},
}

func newSim(t *testing.T, aQueue, bQueue []ikechild.SPI) *simHarness {
	t.Helper()
	h := &simHarness{
		t:       t,
		coords:  make(map[string]*ikechild.Coordinator),
		inboxes: map[string][]*envelope{"A": nil, "B": nil},
	}
	h.coords["A"] = newTestCoordinator(t, "A", aQueue)
	h.coords["B"] = newTestCoordinator(t, "B", bQueue)

	if _, err := h.coords["A"].InstallChild(spiO_A, spiO_B,
		[]ikechild.TrafficSelector{tsPolicyA}, []ikechild.TrafficSelector{tsPolicyB}); err != nil {
		t.Fatalf("install A bootstrap SA: %v", err)
	}
	if _, err := h.coords["B"].InstallChild(spiO_B, spiO_A,
		[]ikechild.TrafficSelector{tsPolicyB}, []ikechild.TrafficSelector{tsPolicyA}); err != nil {
		t.Fatalf("install B bootstrap SA: %v", err)
	}
	return h
}

func newTestCoordinator(t *testing.T, name string, spiQueue []ikechild.SPI) *ikechild.Coordinator {
	t.Helper()
	queue := append([]ikechild.SPI(nil), spiQueue...)
	idx := 0
	cfg := ikechild.Config{
		WindowSize:     64,
		EnableEventLog: true,
		AllocateSPI: func() ikechild.SPI {
			if idx >= len(queue) {
				t.Fatalf("SPI allocator queue exhausted for node %s", name)
			}
			spi := queue[idx]
			idx++
			return spi
		},
		GenerateNonce: func() []byte { return []byte("nr-" + name) },
	}
	return ikechild.NewCoordinator(cfg)
}

func (h *simHarness) peerOf(name string) string {
	if name == "A" {
		return "B"
	}
	return "A"
}

func (h *simHarness) post(from, to string, msg *ikechild.Message) {
	env := &envelope{from: from, to: to, msg: msg}
	h.audit = append(h.audit, env)
	h.inboxes[to] = append(h.inboxes[to], env)
}

func (h *simHarness) deliver(to string, index int) {
	h.t.Helper()
	box := h.inboxes[to]
	if index < 0 || index >= len(box) {
		h.t.Fatalf("deliver %s index %d out of range (len=%d)", to, index, len(box))
	}
	env := box[index]
	h.inboxes[to] = append(append([]*envelope(nil), box[:index]...), box[index+1:]...)

	replies, err := h.coords[to].Handle(env.msg)
	if err != nil {
		h.t.Fatalf("node %s Handle %s exch=%d: %v", to, env.msg.Kind, env.msg.ExchangeID, err)
	}
	peer := h.peerOf(to)
	for _, reply := range replies {
		h.post(to, peer, reply)
	}
}

func (h *simHarness) deliverFront(to string) { h.deliver(to, 0) }

func (h *simHarness) inboxLen(to string) int { return len(h.inboxes[to]) }

// chaosDrain delivers queued envelopes in a deterministic seeded random order
// until both mailboxes are empty. It exercises arbitrary crossing and
// interleaving of requests, responses, DELETEs and ACKs.
func (h *simHarness) chaosDrain(rng *rand.Rand, maxSteps int) {
	h.t.Helper()
	for step := 0; step < maxSteps; step++ {
		na, nb := len(h.inboxes["A"]), len(h.inboxes["B"])
		if na == 0 && nb == 0 {
			return
		}
		to := "A"
		switch {
		case na == 0:
			to = "B"
		case nb == 0:
			to = "A"
		case rng.Intn(2) == 1:
			to = "B"
		}
		h.deliver(to, rng.Intn(len(h.inboxes[to])))
	}
	h.t.Fatalf("chaos drain did not converge within %d steps (A=%d B=%d)",
		maxSteps, len(h.inboxes["A"]), len(h.inboxes["B"]))
}

func (h *simHarness) startRekeys(aNonce, bNonce []byte) {
	h.t.Helper()
	reqA, _, err := h.coords["A"].InitiateRekey(ikechild.RekeyRequest{
		OldSPI:      spiO_A,
		Nonce:       aNonce,
		NewLocalSPI: spiA_NEW,
		TSi:         []ikechild.TrafficSelector{tsXA_TSi},
		TSr:         []ikechild.TrafficSelector{tsXA_TSr},
	})
	if err != nil {
		h.t.Fatalf("A InitiateRekey: %v", err)
	}
	reqB, _, err := h.coords["B"].InitiateRekey(ikechild.RekeyRequest{
		OldSPI:      spiO_B,
		Nonce:       bNonce,
		NewLocalSPI: spiB_NEW,
		TSi:         []ikechild.TrafficSelector{tsXB_TSi},
		TSr:         []ikechild.TrafficSelector{tsXB_TSr},
	})
	if err != nil {
		h.t.Fatalf("B InitiateRekey: %v", err)
	}
	h.post("A", "B", reqA)
	h.post("B", "A", reqB)
}

func assertConverged(t *testing.T, h *simHarness, want winnerExpectation) {
	t.Helper()
	assertConvergedMode(t, h, want, true)
}

func assertConvergedMode(t *testing.T, h *simHarness, want winnerExpectation, checkArbitration bool) {
	t.Helper()

	for _, name := range []string{"A", "B"} {
		views := h.coords[name].ListSAs()
		var live []ikechild.SAView
		for _, view := range views {
			if view.State != ikechild.StateDeleted {
				live = append(live, view)
			}
		}
		if len(live) != 1 {
			t.Fatalf("node %s: expected exactly 1 live SA after convergence, got %d: %v", name, len(live), formatViews(views))
		}
		if live[0].State != ikechild.StateActive || !live[0].Winner {
			t.Fatalf("node %s: survivor not active winner: %+v", name, live[0])
		}
	}

	checkSPIView(t, h, "A", want.aLocal, ikechild.DirectionInbound, ikechild.StateActive)
	checkSPIView(t, h, "A", want.aRemote, ikechild.DirectionOutbound, ikechild.StateActive)
	checkSPIView(t, h, "B", want.bLocal, ikechild.DirectionInbound, ikechild.StateActive)
	checkSPIView(t, h, "B", want.bRemote, ikechild.DirectionOutbound, ikechild.StateActive)

	for _, spi := range want.gone {
		for _, name := range []string{"A", "B"} {
			if view, dir, ok := h.coords[name].LookupSPI(spi); ok {
				t.Fatalf("SPI %s still mapped on %s as %s (%s)", spi, name, dir, view.State)
			}
		}
	}

	if checkArbitration {
		// Both coordinators must derive the same global winner from the same nonces.
		aArb := h.coords["A"].Arbitrations()
		bArb := h.coords["B"].Arbitrations()
		if len(aArb) != 1 || !aArb[0].Decided || len(bArb) != 1 || !bArb[0].Decided {
			t.Fatalf("expected one decided arbitration per node: A=%+v B=%+v", aArb, bArb)
		}
		aWins := aArb[0].Decision == ikechild.SideLocal
		bSeesAWinner := bArb[0].Decision == ikechild.SidePeer
		if aWins != (want.global == "A") || bSeesAWinner != (want.global == "A") {
			t.Fatalf("arbitration mismatch: A decision=%s B decision=%s, want global winner %s",
				aArb[0].Decision, bArb[0].Decision, want.global)
		}
	}

	// No DELETE may ever target the surviving winner SPIs.
	winnerSPIs := map[ikechild.SPI]struct{}{want.aLocal: {}, want.aRemote: {}}
	for _, env := range h.audit {
		if env.msg.Kind != ikechild.MessageDelete {
			continue
		}
		for _, spi := range env.msg.DeleteSPIs {
			if _, isWinner := winnerSPIs[spi]; isWinner {
				t.Fatalf("safety violation: winner SPI %s targeted by DELETE %s->%s (exch=%d)",
					spi, env.from, env.to, env.msg.ExchangeID)
			}
		}
	}
}

func checkSPIView(t *testing.T, h *simHarness, node string, spi ikechild.SPI, dir ikechild.Direction, state ikechild.SAState) {
	t.Helper()
	view, gotDir, ok := h.coords[node].LookupSPI(spi)
	if !ok {
		t.Fatalf("node %s missing winner SPI %s", node, spi)
	}
	if gotDir != dir {
		t.Fatalf("node %s SPI %s direction=%s want %s", node, spi, gotDir, dir)
	}
	if view.State != state {
		t.Fatalf("node %s SPI %s state=%s want %s", node, spi, view.State, state)
	}
}

func formatViews(views []ikechild.SAView) string {
	out := ""
	for _, v := range views {
		out += fmt.Sprintf("{id=%d state=%s local=%s remote=%s winner=%v} ", v.ID, v.State, v.LocalSPI, v.RemoteSPI, v.Winner)
	}
	return out
}

// probeWinnerTraffic sends a batch of packets in both directions over the
// converged winner pair and verifies ESN acceptance plus an explicit replay.
func probeWinnerTraffic(t *testing.T, h *simHarness, want winnerExpectation) {
	t.Helper()
	probeDirection := func(from, to string, outSPI, inSPI ikechild.SPI, packets int) {
		t.Helper()
		var lastLow uint32
		var lastFull uint64
		for i := 0; i < packets; i++ {
			full, low, err := h.coords[from].NextOutbound(outSPI)
			if err != nil {
				t.Fatalf("%s outbound SPI %s: %v", from, outSPI, err)
			}
			lastFull, lastLow = full, low
			res, err := h.coords[to].InboundSequence(inSPI, low)
			if err != nil {
				t.Fatalf("%s inbound SPI %s: %v", to, inSPI, err)
			}
			if res.Verdict != ikechild.VerdictAccept || res.FullSeq != full {
				t.Fatalf("%s->%s packet %d full=%d inferred=%d verdict=%s",
					from, to, i, full, res.FullSeq, res.Verdict)
			}
		}
		res, err := h.coords[to].InboundSequence(inSPI, lastLow)
		if err != nil {
			t.Fatalf("replay inbound: %v", err)
		}
		if res.Verdict != ikechild.VerdictReplay || res.FullSeq != lastFull {
			t.Fatalf("replay low=%#x verdict=%s full=%d", lastLow, res.Verdict, res.FullSeq)
		}
	}
	probeDirection("A", "B", want.aRemote, want.bLocal, 32)
	probeDirection("B", "A", want.bRemote, want.aLocal, 32)
}

func assertWinnerTS(t *testing.T, h *simHarness, want winnerExpectation, aLocalTS, aRemoteTS []ikechild.TrafficSelector) {
	t.Helper()
	viewA, ok := h.coords["A"].ActiveSA()
	if !ok {
		t.Fatal("A has no active SA")
	}
	if !sameTSList(viewA.LocalTS, aLocalTS) || !sameTSList(viewA.RemoteTS, aRemoteTS) {
		t.Fatalf("A winner TS mismatch:\n local  got=%s want=%s\n remote got=%s want=%s",
			formatTS(viewA.LocalTS), formatTS(aLocalTS), formatTS(viewA.RemoteTS), formatTS(aRemoteTS))
	}
	viewB, ok := h.coords["B"].ActiveSA()
	if !ok {
		t.Fatal("B has no active SA")
	}
	if !sameTSList(viewB.LocalTS, aRemoteTS) || !sameTSList(viewB.RemoteTS, aLocalTS) {
		t.Fatalf("B winner TS orientation mismatch:\n local  got=%s want=%s\n remote got=%s want=%s",
			formatTS(viewB.LocalTS), formatTS(aRemoteTS), formatTS(viewB.RemoteTS), formatTS(aLocalTS))
	}
}

func sameTSList(got, want []ikechild.TrafficSelector) bool {
	if len(got) != len(want) {
		return false
	}
	for i := range got {
		if !sameTS(got[i], want[i]) {
			return false
		}
	}
	return true
}

func formatTS(list []ikechild.TrafficSelector) string {
	out := ""
	for _, ts := range list {
		out += ts.String() + " "
	}
	return out
}

// TestSim_SimultaneousRekey_InterleavedScript walks a fully specified nasty
// ordering for the case where A owns the smaller nonce: B's loser DELETE for
// its half-created candidate reaches A before B's rekey request; A's winner
// response is delayed until after the cross request and loser DELETEs; the
// loser pair's DELETE is processed before the delayed CREATE response.
func TestSim_SimultaneousRekey_InterleavedScript(t *testing.T) {
	h := newSim(t, []ikechild.SPI{spiA_FOR_B}, []ikechild.SPI{spiB_FOR_A})
	h.startRekeys(nonceASmall, nonceBSmall)

	// 1. ReqA reaches B first. B detects the collision, loses arbitration
	//    (nB > nA), activates the winning P_A responder SA and emits the
	//    RespA plus a DELETE for its loser candidate cB (SPI spiB_NEW).
	if h.inboxLen("B") != 1 {
		t.Fatalf("B inbox len=%d want 1", h.inboxLen("B"))
	}
	h.deliverFront("B")
	if got := h.inboxLen("A"); got != 3 { // ReqB, RespA, DelCB
		t.Fatalf("A inbox len after B handles ReqA = %d want 3", got)
	}

	// 2. Deliver B's loser DELETE (index 2) to A before ReqB: the SPI is
	//    unknown, so A records a tombstone and returns an ACK.
	h.deliver("A", 2)
	if got := h.inboxLen("B"); got != 1 { // ACK for DelCB
		t.Fatalf("B inbox after unknown DELETE = %d want 1", got)
	}

	// 3. Now deliver ReqB (index 0). A wins arbitration; its incoming P_B
	//    candidate hits the spiB_NEW tombstone and is marked delete-pending;
	//    A returns RespB and DELETEs P_B with both SPIs.
	h.deliver("A", 0)
	if got := h.inboxLen("A"); got != 1 { // only delayed RespA remains
		t.Fatalf("A inbox after ReqB = %d want 1", got)
	}

	// 4. Deliver the delayed winner RespA to A. A activates P_A and retires
	//    the bootstrap O, emitting DELETE(O).
	h.deliverFront("A")
	if got := h.inboxLen("A"); got != 0 {
		t.Fatalf("A inbox after RespA = %d want 0", got)
	}

	// B mailbox order: ACK(DelCB), RespB, DelP_B, DelO. Deliver DelP_B (index
	// 2) before RespB (index 1): it removes B's cB via spiB_NEW and tombstones
	// spiA_FOR_B; the returned ACK goes to A.
	if got := h.inboxLen("B"); got != 4 {
		t.Fatalf("B inbox len=%d want 4", got)
	}
	h.deliver("B", 2)

	// 5. The delayed RespB now reaches B after its candidate was deleted: it
	//    must be ignored without resurrecting the SA.
	h.deliver("B", 1)

	// 6. Deliver DELETE(O) (now index 1) to B, removing the bootstrap pair.
	h.deliver("B", 1)

	// 7. Drain the ACK for B's own DelCB (idempotent finalization).
	h.deliverFront("B")
	if h.inboxLen("B") != 0 {
		t.Fatalf("B inbox not empty: %d", h.inboxLen("B"))
	}

	// 8. A holds the ACKs for DelP_B and DelO; delivering them finalizes the
	//    local teardown records.
	for h.inboxLen("A") > 0 {
		h.deliverFront("A")
	}

	assertConverged(t, h, winnerA)
	assertWinnerTS(t, h, winnerA, []ikechild.TrafficSelector{tsXA_TSi}, []ikechild.TrafficSelector{tsXA_TSr})
	probeWinnerTraffic(t, h, winnerA)

	events := h.coords["A"].Events()
	if !hasEvent(events, ikechild.EventArbitration) || !hasEvent(events, ikechild.EventDeleteUnknown) {
		t.Fatalf("A audit missing arbitration/unknown-delete events: %+v", events)
	}
	eventsB := h.coords["B"].Events()
	if !hasEvent(eventsB, ikechild.EventArbitration) {
		t.Fatalf("B audit missing arbitration event: %+v", eventsB)
	}
}

// TestSim_SimultaneousRekey_ChaosInterleavings explores many deterministic
// delivery permutations for both nonce orderings and asserts the safety
// invariant every time: one active winner pair, all other SAs torn down,
// consistent arbitration and working ESN traffic.
func TestSim_SimultaneousRekey_ChaosInterleavings(t *testing.T) {
	orders := []struct {
		name   string
		aNonce []byte
		bNonce []byte
		want   winnerExpectation
	}{
		{"A_smaller_nonce_wins", nonceASmall, nonceBSmall, winnerA},
		{"B_smaller_nonce_wins", nonceBSmall, nonceASmall, winnerB},
	}
	for _, order := range orders {
		for seed := int64(1); seed <= 48; seed++ {
			t.Run(fmt.Sprintf("%s/seed-%02d", order.name, seed), func(t *testing.T) {
				h := newSim(t, []ikechild.SPI{spiA_FOR_B}, []ikechild.SPI{spiB_FOR_A})
				h.startRekeys(order.aNonce, order.bNonce)
				h.chaosDrain(rand.New(rand.NewSource(seed*7919+int64(len(order.name)))), 4096)
				assertConverged(t, h, order.want)
				probeWinnerTraffic(t, h, order.want)
			})
		}
	}
}

// TestSim_SequentialRekey covers the ordinary (non-colliding) rekey path:
// the response installs the new pair and the bootstrap SA is deleted.
func TestSim_SequentialRekey(t *testing.T) {
	h := newSim(t, []ikechild.SPI{spiA_FOR_B}, []ikechild.SPI{spiB_FOR_A})

	reqA, _, err := h.coords["A"].InitiateRekey(ikechild.RekeyRequest{
		OldSPI:      spiO_A,
		Nonce:       nonceASmall,
		NewLocalSPI: spiA_NEW,
		TSi:         []ikechild.TrafficSelector{tsXA_TSi},
		TSr:         []ikechild.TrafficSelector{tsXA_TSr},
	})
	if err != nil {
		t.Fatal(err)
	}
	h.post("A", "B", reqA)

	h.deliverFront("B") // B answers and activates P_A as responder
	h.deliverFront("A") // A processes response, activates P_A, emits DELETE(O)

	// B receives DELETE(O), removes O_B and ACKs; A processes the ACK.
	for h.inboxLen("B") > 0 {
		h.deliverFront("B")
	}
	for h.inboxLen("A") > 0 {
		h.deliverFront("A")
	}

	want := winnerA
	assertConvergedMode(t, h, want, false)
	assertWinnerTS(t, h, want, []ikechild.TrafficSelector{tsXA_TSi}, []ikechild.TrafficSelector{tsXA_TSr})
	probeWinnerTraffic(t, h, want)
}

// TestSim_HalfCloseTeardown verifies graceful half-close: outbound stops
// immediately while inbound ESN draining still works; DELETE/ACK converges
// both maps; duplicate and unknown-SPI DELETEs are idempotent.
func TestSim_HalfCloseTeardown(t *testing.T) {
	h := newSim(t, nil, nil)
	views := h.coords["A"].ListSAs()
	if len(views) != 1 {
		t.Fatalf("expected one bootstrap SA on A, got %d", len(views))
	}
	oldID := views[0].ID

	del, err := h.coords["A"].BeginHalfClose(oldID)
	if err != nil {
		t.Fatalf("BeginHalfClose: %v", err)
	}
	if del.Kind != ikechild.MessageDelete {
		t.Fatalf("expected DELETE message, got %s", del.Kind)
	}

	// Outbound is closed right away...
	if _, _, err := h.coords["A"].NextOutbound(spiO_B); err != ikechild.ErrOutboundClosed {
		t.Fatalf("NextOutbound after half-close err=%v want ErrOutboundClosed", err)
	}
	// ...but the inbound window still drains and performs anti-replay checks.
	res, err := h.coords["A"].InboundSequence(spiO_A, 1)
	if err != nil {
		t.Fatalf("inbound drain during half-close: %v", err)
	}
	if res.Verdict != ikechild.VerdictAccept || res.State != ikechild.StateDeletePending {
		t.Fatalf("drain result=%+v", res)
	}

	h.post("A", "B", del)
	h.deliverFront("B") // B deletes O_B and returns ACK
	for h.inboxLen("A") > 0 {
		h.deliverFront("A") // A finalizes O_A on ACK
	}

	for _, name := range []string{"A", "B"} {
		for _, spi := range []ikechild.SPI{spiO_A, spiO_B} {
			if _, _, ok := h.coords[name].LookupSPI(spi); ok {
				t.Fatalf("SPI %s still mapped on %s after half-close", spi, name)
			}
		}
		views := h.coords[name].ListSAs()
		if len(views) != 1 || views[0].State != ikechild.StateDeleted {
			t.Fatalf("node %s SA views after close: %v", name, formatViews(views))
		}
	}

	// Duplicate DELETE for the same SPIs is harmless and still ACKed.
	duplicate := &ikechild.Message{Kind: ikechild.MessageDelete, ExchangeID: 999, DeleteSPIs: []ikechild.SPI{spiO_A, spiO_B}}
	replies, err := h.coords["B"].Handle(duplicate)
	if err != nil || len(replies) != 1 || replies[0].Kind != ikechild.MessageInformationalAck {
		t.Fatalf("duplicate DELETE handling: replies=%v err=%v", replies, err)
	}
	// DELETE for a never-seen SPI records a tombstone and does not error.
	unknown := &ikechild.Message{Kind: ikechild.MessageDelete, ExchangeID: 1000, DeleteSPIs: []ikechild.SPI{0xdeadbeef}}
	if _, err := h.coords["A"].Handle(unknown); err != nil {
		t.Fatalf("unknown SPI DELETE must be idempotent: %v", err)
	}
}

// TestCoordinator_SPIMapping exercises the bidirectional map directly.
func TestCoordinator_SPIMapping(t *testing.T) {
	c := ikechild.NewCoordinator(ikechild.Config{EnableEventLog: true})
	view, err := c.InstallChild(0x00000010, 0x00000020, nil, nil)
	if err != nil {
		t.Fatal(err)
	}
	if view.State != ikechild.StateActive {
		t.Fatalf("bootstrap state=%s", view.State)
	}
	if _, err := c.InstallChild(0x00000010, 0x00000030, nil, nil); !errors.Is(err, ikechild.ErrDuplicateSPI) {
		t.Fatalf("duplicate local SPI err=%v want ErrDuplicateSPI", err)
	}
	if _, err := c.InstallChild(0x00000040, 0x00000020, nil, nil); !errors.Is(err, ikechild.ErrDuplicateSPI) {
		t.Fatalf("duplicate remote SPI err=%v want ErrDuplicateSPI", err)
	}
	if _, dir, ok := c.LookupSPI(0x10); !ok || dir != ikechild.DirectionInbound {
		t.Fatalf("lookup 0x10 dir=%s ok=%v", dir, ok)
	}
	if _, dir, ok := c.LookupSPI(0x20); !ok || dir != ikechild.DirectionOutbound {
		t.Fatalf("lookup 0x20 dir=%s ok=%v", dir, ok)
	}
	if _, _, ok := c.LookupSPI(0x99); ok {
		t.Fatal("unknown SPI must not resolve")
	}
	res, err := c.InboundSequence(0x10, 7)
	if err != nil || res.Verdict != ikechild.VerdictAccept || res.FullSeq != 7 {
		t.Fatalf("inbound seq: %+v err=%v", res, err)
	}
	if _, err := c.InboundSequence(0x99, 1); err == nil {
		t.Fatal("inbound unknown SPI must error")
	}
}

func hasEvent(events []ikechild.Event, want ikechild.EventType) bool {
	for _, ev := range events {
		if ev.Type == want {
			return true
		}
	}
	return false
}
