package lacp

import (
	"testing"
	"time"
)

func TestRXCurrentExpiredDefaultedShortTimeout(t *testing.T) {
	g := newTestGroup(t, 1)
	if _, err := g.AddPort(PortConfig{Number: 1, Priority: 10}); err != nil {
		t.Fatal(err)
	}

	deliver(t, g, 1, 0x0100, false, true)
	if s := statusByPort(g)[1]; s.RX != RXCurrent {
		t.Fatalf("RX = %s, want CURRENT", s.RX)
	}

	// Short timeout: at just under 3s the PDU is still CURRENT.
	g.TickVirtual(ShortTimeoutTime - time.Millisecond)
	if s := statusByPort(g)[1]; s.RX != RXCurrent {
		t.Fatalf("RX = %s, want CURRENT before 3s", s.RX)
	}

	// At 3s without a fresh PDU the machine falls back to EXPIRED.
	g.TickVirtual(2 * time.Millisecond)
	if s := statusByPort(g)[1]; s.RX != RXExpired {
		t.Fatalf("RX = %s, want EXPIRED", s.RX)
	}

	// EXPIRED waits another 3s before DEFAULTED.
	g.TickVirtual(ExpiredTimeoutTime - time.Millisecond)
	if s := statusByPort(g)[1]; s.RX != RXExpired {
		t.Fatalf("RX = %s, want EXPIRED during grace", s.RX)
	}
	g.TickVirtual(2 * time.Millisecond)
	if s := statusByPort(g)[1]; s.RX != RXDefaulted {
		t.Fatalf("RX = %s, want DEFAULTED", s.RX)
	}
	if s := statusByPort(g)[1]; s.PartnerValid {
		t.Fatal("partner info must be cleared in DEFAULTED")
	}
}

func TestRXLongTimeout90Seconds(t *testing.T) {
	g := newTestGroup(t, 1)
	if _, err := g.AddPort(PortConfig{Number: 1, Priority: 10}); err != nil {
		t.Fatal(err)
	}
	deliver(t, g, 1, 0x0100, false, false)

	g.TickVirtual(LongTimeoutTime - time.Millisecond)
	if s := statusByPort(g)[1]; s.RX != RXCurrent {
		t.Fatalf("RX = %s, want CURRENT at 89.999s", s.RX)
	}
	g.TickVirtual(2 * time.Millisecond)
	if s := statusByPort(g)[1]; s.RX != RXExpired {
		t.Fatalf("RX = %s, want EXPIRED at 90s", s.RX)
	}
}

func TestRXRecoveryFromExpired(t *testing.T) {
	g := newTestGroup(t, 1)
	if _, err := g.AddPort(PortConfig{Number: 1, Priority: 10}); err != nil {
		t.Fatal(err)
	}
	deliver(t, g, 1, 0x0100, false, true)
	g.TickVirtual(ShortTimeoutTime + time.Millisecond)
	if s := statusByPort(g)[1]; s.RX != RXExpired {
		t.Fatalf("RX = %s, want EXPIRED", s.RX)
	}
	deliver(t, g, 1, 0x0100, false, true)
	if s := statusByPort(g)[1]; s.RX != RXCurrent {
		t.Fatalf("RX = %s, want CURRENT after fresh PDU", s.RX)
	}
}

func TestMaxActiveLinksStandbyAndFailover(t *testing.T) {
	g := newTestGroup(t, 2)
	prio := map[uint16]uint16{1: 10, 2: 20, 3: 30, 4: 40}
	partners := addPorts(t, g, prio)

	for _, number := range []uint16{1, 2, 3, 4} {
		deliver(t, g, number, partners[number], false, false)
	}
	converge(t, g, partners)

	st := statusByPort(g)
	wantSel := map[uint16]Selection{
		1: SelectionSelected,
		2: SelectionSelected,
		3: SelectionStandby,
		4: SelectionStandby,
	}
	for port, want := range wantSel {
		if st[port].Selection != want {
			t.Fatalf("port %d selection = %s, want %s", port, st[port].Selection, want)
		}
	}
	if !st[1].Distributing || !st[2].Distributing {
		t.Fatal("selected ports must be distributing")
	}
	if st[3].Distributing || st[4].Distributing {
		t.Fatal("standby ports must not distribute traffic")
	}
	if st[3].MUX != MUXAttached {
		t.Fatalf("standby MUX = %s, want ATTACHED (hot standby)", st[3].MUX)
	}

	// Active port 1 fails: the highest-priority standby (port 3) is promoted
	// immediately, without waiting for a periodic tick.
	start := time.Now()
	if err := g.SetEnabled(1, false); err != nil {
		t.Fatal(err)
	}
	if elapsed := time.Since(start); elapsed > 50*time.Millisecond {
		t.Fatalf("failover took %v, want sub-50ms", elapsed)
	}
	converge(t, g, partners)

	st = statusByPort(g)
	if st[1].RX != RXPortDisabled || st[1].Selection != SelectionUnselected {
		t.Fatalf("failed port RX=%s sel=%s", st[1].RX, st[1].Selection)
	}
	if st[2].Selection != SelectionSelected || st[3].Selection != SelectionSelected {
		t.Fatalf("after failover sel: p2=%s p3=%s, want SELECTED", st[2].Selection, st[3].Selection)
	}
	if st[4].Selection != SelectionStandby {
		t.Fatalf("port 4 = %s, want STANDBY", st[4].Selection)
	}
	if !st[3].Distributing {
		t.Fatal("promoted port 3 must be distributing")
	}
}

func TestSelectionOrderingByPortPriorityAndNumber(t *testing.T) {
	g := newTestGroup(t, 2)
	// Equal priority: PortNumber breaks the tie deterministically.
	prio := map[uint16]uint16{8: 50, 2: 50, 5: 50}
	partners := addPorts(t, g, prio)
	for _, number := range []uint16{2, 5, 8} {
		deliver(t, g, number, partners[number], false, false)
	}
	converge(t, g, partners)
	st := statusByPort(g)
	if st[2].Selection != SelectionSelected || st[5].Selection != SelectionSelected {
		t.Fatalf("p2=%s p5=%s, want the two lowest numbers SELECTED", st[2].Selection, st[5].Selection)
	}
	if st[8].Selection != SelectionStandby {
		t.Fatalf("p8=%s, want STANDBY", st[8].Selection)
	}
}

func TestIndividualLinkNeverAggregates(t *testing.T) {
	g := newTestGroup(t, 4)
	partners := addPorts(t, g, map[uint16]uint16{1: 10, 2: 20})

	deliver(t, g, 1, partners[1], false, false)
	// Port 2 presents itself as an individual (non-aggregatable) link.
	pdu := peerPDU(2, partners[2], false, false)
	pdu.Actor.State = pdu.Actor.State.Clear(StateAggregation)
	frame, _ := pdu.MarshalBinary()
	if err := g.HandlePDU(2, frame); err != nil {
		t.Fatal(err)
	}
	// Keep replaying the individual (non-aggregatable) advertisement through
	// the wait timer; the generic converge helper must not override it.
	for i := 0; i < 3; i++ {
		ind, _ := peerPDU(2, partners[2], false, false).MarshalBinary()
		indPDU, _ := ParseLACPDU(ind)
		indPDU.Actor.State = indPDU.Actor.State.Clear(StateAggregation)
		indFrame, _ := indPDU.MarshalBinary()
		if err := g.HandlePDU(2, indFrame); err != nil {
			t.Fatal(err)
		}
		deliver(t, g, 1, partners[1], statusByPort(g)[1].Sync, false)
		g.TickVirtual(AggregateWaitTime + time.Millisecond)
	}

	st := statusByPort(g)
	if st[2].Selection != SelectionUnselected || st[2].MUX != MUXDetached {
		t.Fatalf("individual link sel=%s mux=%s, want UNSELECTED/DETACHED",
			st[2].Selection, st[2].MUX)
	}
	if st[1].Selection != SelectionSelected || !st[1].Distributing {
		t.Fatal("aggregatable port 1 must still carry traffic alone")
	}
}

func TestMUXUnidirectionalDesyncClosesDistributing(t *testing.T) {
	g := newTestGroup(t, 2)
	partners := addPorts(t, g, map[uint16]uint16{1: 10})
	deliver(t, g, 1, partners[1], false, false)
	converge(t, g, partners)

	st := statusByPort(g)[1]
	if st.MUX != MUXCollectingDistributing || !st.Distributing {
		t.Fatalf("precondition: mux=%s distributing=%v", st.MUX, st.Distributing)
	}

	// The partner now reports us as NOT synchronized (one-way fault). The MUX
	// must leave COLLECTING_DISTRIBUTING on the very next PDU.
	frame, _ := peerPDU(1, partners[1], false, false).MarshalBinary()
	bad, _ := ParseLACPDU(frame)
	bad.Partner.State = bad.Partner.State.Clear(StateSync)
	badFrame, _ := bad.MarshalBinary()
	if err := g.HandlePDU(1, badFrame); err != nil {
		t.Fatal(err)
	}

	st = statusByPort(g)[1]
	if st.Distributing || st.Collecting {
		t.Fatalf("black-hole guard failed: collecting=%v distributing=%v",
			st.Collecting, st.Distributing)
	}
	if st.MUX != MUXAttached {
		t.Fatalf("MUX = %s, want ATTACHED after peer desync", st.MUX)
	}

	// Re-synchronization restores forwarding after the wait timer.
	converge(t, g, partners)
	st = statusByPort(g)[1]
	if st.MUX != MUXCollectingDistributing || !st.Distributing {
		t.Fatalf("recovery failed: mux=%s distributing=%v", st.MUX, st.Distributing)
	}
}

func TestPerPortThreePPSTransmitLimit(t *testing.T) {
	var sent int
	g, err := NewGroup(GroupConfig{
		SystemPriority: actorSysPrio,
		System:         actorMAC(),
		AdminKey:       groupKey,
		MaxActiveLinks: 1,
		Active:         true,
		OnTransmit:     func(uint16, []byte) { sent++ },
	})
	if err != nil {
		t.Fatal(err)
	}
	if _, err := g.AddPort(PortConfig{Number: 1, Priority: 10}); err != nil {
		t.Fatal(err)
	}
	baseline := sent

	// Five NTT events all land in the same one-second window as the initial
	// AddPort transmission. Only two more fit and the rest are held back.
	for i := 0; i < 5; i++ {
		if err := g.NotifyNTT(1); err != nil {
			t.Fatal(err)
		}
	}
	if sent-baseline != maxTXPerSecond-1 {
		t.Fatalf("sent %d new PDUs in the shared window, want %d",
			sent-baseline, maxTXPerSecond-1)
	}
	if total := statusByPort(g)[1].Stats.PDUsTransmitted; total != maxTXPerSecond {
		t.Fatalf("total window transmissions %d, want %d", total, maxTXPerSecond)
	}
	if limited := statusByPort(g)[1].Stats.TXRateLimited; limited != 3 {
		t.Fatalf("rate-limited count = %d, want 3", limited)
	}

	// A fresh one-second window opens: the queued NTT is finally transmitted.
	before := sent
	g.TickVirtual(time.Second + time.Millisecond)
	if sent-before == 0 {
		t.Fatal("queued NTT must be transmitted once the window resets")
	}
	if sent > maxTXPerSecond+1 {
		t.Fatalf("sent %d, limiter leaked across windows", sent)
	}
}

func TestRateLimitIsRollingWindow(t *testing.T) {
	var sent int
	g, err := NewGroup(GroupConfig{
		SystemPriority: actorSysPrio,
		System:         actorMAC(),
		AdminKey:       groupKey,
		MaxActiveLinks: 1,
		Active:         true,
		OnTransmit:     func(uint16, []byte) { sent++ },
	})
	if err != nil {
		t.Fatal(err)
	}
	if _, err := g.AddPort(PortConfig{Number: 1, Priority: 10}); err != nil {
		t.Fatal(err)
	}
	// Fill the first window, then advance 400 ms at a time: no fixed-second
	// reset should let more than three PDUs occupy any 1s window.
	for i := 0; i < 3; i++ {
		if err := g.NotifyNTT(1); err != nil {
			t.Fatal(err)
		}
	}
	firstWindow := sent
	g.TickVirtual(400 * time.Millisecond)
	if err := g.NotifyNTT(1); err != nil {
		t.Fatal(err)
	}
	if sent != firstWindow {
		t.Fatalf("packet admitted only 400ms after window filled: sent=%d", sent)
	}
	g.TickVirtual(601 * time.Millisecond)
	if err := g.NotifyNTT(1); err != nil {
		t.Fatal(err)
	}
	// The oldest packet ages out and queued NTTs flush, but the rolling window
	// still caps occupancy: no more than three timestamps may sit within 1s.
	p := g.portByID[1]
	if n := len(p.txWindow); n > maxTXPerSecond {
		t.Fatalf("rolling window holds %d packets, cap is %d", n, maxTXPerSecond)
	}
	if sent <= firstWindow {
		t.Fatal("expected queued NTT to flush once capacity frees up")
	}
}

func TestPeriodicFastAndSlowCadence(t *testing.T) {
	var frames [][]byte
	g, err := NewGroup(GroupConfig{
		SystemPriority: actorSysPrio,
		System:         actorMAC(),
		AdminKey:       groupKey,
		MaxActiveLinks: 1,
		Active:         true,
		OnTransmit:     func(_ uint16, pdu []byte) { frames = append(frames, append([]byte(nil), pdu...)) },
	})
	if err != nil {
		t.Fatal(err)
	}
	if _, err := g.AddPort(PortConfig{Number: 1, Priority: 10}); err != nil {
		t.Fatal(err)
	}

	// Short-timeout partner selects the fast 1s cadence.
	deliver(t, g, 1, 0x0100, false, true)
	g.TickVirtual(FastPeriodicTime)
	g.TickVirtual(FastPeriodicTime)
	if s := statusByPort(g)[1]; s.Periodic != PeriodicFast {
		t.Fatalf("periodic = %s, want FAST", s.Periodic)
	}

	// Switching the partner to long timeout moves to the slow 30s cadence.
	deliver(t, g, 1, 0x0100, false, false)
	if s := statusByPort(g)[1]; s.Periodic != PeriodicSlow {
		t.Fatalf("periodic = %s, want SLOW", s.Periodic)
	}
	g.TickVirtual(SlowPeriodicTime)
	if s := statusByPort(g)[1]; s.Stats.PDUsTransmitted == 0 {
		t.Fatal("expected slow periodic transmission")
	}
}
