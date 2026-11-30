package qos2_test

import (
	"fmt"
	"math/rand"
	"testing"

	q "prescreen.local/ps-ab5ed0ceb6"
)

type simEvent struct {
	at       int
	packet   q.Packet
	toServer bool
}

type lossySim struct {
	t         *testing.T
	rng       *rand.Rand
	client    *q.Session
	server    *q.Session
	rm        uint16
	step      int
	lossy     bool
	lossPct   int
	events    []simEvent
	delivered map[string]int
	// minAt preserves per-direction, per-Packet-ID ordering. MQTT runs over an
	// ordered transport, so a later PUBREL must not overtake an earlier
	// PUBLISH for the same identifier. Different messages may still be
	// reordered freely.
	minAt map[string]int
}

func (s *lossySim) schedule(p q.Packet, toServer bool) {
	if s.lossy && s.rng.Intn(100) < s.lossPct {
		return
	}
	delay := 0
	if s.lossy {
		delay = 1 + s.rng.Intn(3)
	}
	at := s.step + delay
	if p.PacketID != 0 {
		key := fmt.Sprintf("%t/%d", toServer, p.PacketID)
		if previous, ok := s.minAt[key]; ok && at <= previous {
			at = previous + 1
		}
		s.minAt[key] = at
	}
	s.events = append(s.events, simEvent{at: at, packet: p, toServer: toServer})
}

func (s *lossySim) checkWindows() {
	s.t.Helper()
	if got := s.client.InFlightCount(); got > int(s.rm) {
		s.t.Fatalf("sender window overrun: %d > %d", got, s.rm)
	}
	if got := s.server.PendingCount(); got > int(s.rm) {
		s.t.Fatalf("receiver window overrun: %d > %d", got, s.rm)
	}
}

func (s *lossySim) deliver(event simEvent) {
	s.t.Helper()
	var (
		res q.Result
		err error
	)
	if event.toServer {
		res, err = s.server.Handle(event.packet)
		if err == nil {
			for _, msg := range res.Delivered {
				key := string(msg.Payload)
				s.delivered[key]++
				if s.delivered[key] > 1 {
					s.t.Fatalf("duplicate delivery of %q after %s id=%d", key, event.packet.Type, event.packet.PacketID)
				}
			}
		}
	} else {
		res, err = s.client.Handle(event.packet)
	}
	if err != nil {
		s.t.Fatalf("handle %s id=%d reason=0x%02x: %v", event.packet.Type, event.packet.PacketID, byte(event.packet.ReasonCode), err)
	}
	for _, out := range res.Out {
		s.schedule(out, !event.toServer)
	}
	s.checkWindows()
}

func (s *lossySim) processDue(step int) {
	var due, rest []simEvent
	for _, event := range s.events {
		if event.at <= step {
			due = append(due, event)
		} else {
			rest = append(rest, event)
		}
	}
	s.events = rest
	s.rng.Shuffle(len(due), func(i, j int) { due[i], due[j] = due[j], due[i] })
	for _, event := range due {
		s.deliver(event)
	}
}

func (s *lossySim) reconnect() {
	// Packets still on the wire are lost when the network connection drops.
	s.events = nil
	s.client.Disconnect()
	s.server.Disconnect()
	out, err := s.client.Connect(false, s.rm)
	if err != nil {
		s.t.Fatalf("client reconnect: %v", err)
	}
	if _, err := s.server.Connect(false, s.rm); err != nil {
		s.t.Fatalf("server reconnect: %v", err)
	}
	for _, p := range out {
		s.schedule(p, true)
	}
	s.checkWindows()
}

func TestLossyReorderedReconnectEventStream(t *testing.T) {
	for seed := int64(1); seed <= 12; seed++ {
		seed := seed
		t.Run(fmt.Sprintf("seed-%d", seed), func(t *testing.T) {
			runLossySimulation(t, seed, 24, 4)
		})
	}
}

func runLossySimulation(t *testing.T, seed int64, messageCount int, rm uint16) {
	t.Helper()
	rng := rand.New(rand.NewSource(seed))
	sim := &lossySim{
		t:         t,
		rng:       rng,
		client:    q.NewSession(q.Config{PeerReceiveMaximum: rm, ReceiveMaximum: rm}),
		server:    q.NewSession(q.Config{PeerReceiveMaximum: rm, ReceiveMaximum: rm}),
		rm:        rm,
		lossy:     true,
		lossPct:   35,
		delivered: make(map[string]int),
		minAt:     make(map[string]int),
	}

	names := make([]string, 0, messageCount)
	for i := 0; i < messageCount; i++ {
		name := fmt.Sprintf("m-%02d", i)
		names = append(names, name)
		res, err := sim.client.Publish(testMessage(name, q.QoS2))
		if err != nil {
			t.Fatalf("publish %s: %v", name, err)
		}
		for _, p := range res.Out {
			sim.schedule(p, true)
		}
		sim.checkWindows()
	}
	if sim.client.InFlightCount() != int(rm) || sim.client.QueuedCount() != messageCount-int(rm) {
		t.Fatalf("initial window state = %d in flight / %d queued, want %d/%d",
			sim.client.InFlightCount(), sim.client.QueuedCount(), rm, messageCount-int(rm))
	}

	reconnects := map[int]bool{40: true, 90: true, 140: true}
	for step := 0; step <= 180; step++ {
		sim.step = step
		if reconnects[step] {
			sim.reconnect()
		}
		sim.processDue(step)
	}

	// Final recovery: a reliable network and a clean reconnect. All remaining
	// session state must be retransmitted and every message delivered exactly
	// once.
	sim.lossy = false
	sim.events = nil
	sim.step = 1_000_000
	sim.reconnect()

	for rounds := 0; len(sim.events) > 0; rounds++ {
		if rounds > 100_000 {
			t.Fatalf("final drain did not converge, %d events remain", len(sim.events))
		}
		sim.processDue(sim.step)
		sim.step++
	}

	for _, name := range names {
		if got := sim.delivered[name]; got != 1 {
			t.Fatalf("%s delivered %d times, want exactly 1", name, got)
		}
	}
	if len(sim.delivered) != messageCount {
		t.Fatalf("delivered %d distinct messages, want %d", len(sim.delivered), messageCount)
	}
	if sim.client.InFlightCount() != 0 {
		t.Fatalf("sender leaked %d window slots", sim.client.InFlightCount())
	}
	if sim.client.QueuedCount() != 0 {
		t.Fatalf("sender queue retained %d messages", sim.client.QueuedCount())
	}
	if sim.client.Sender.PacketIDPool().Len() != 0 {
		t.Fatalf("sender leaked %d packet identifiers", sim.client.Sender.PacketIDPool().Len())
	}
	if sim.server.PendingCount() != 0 {
		t.Fatalf("receiver leaked %d latched identifiers", sim.server.PendingCount())
	}
}
