package swim_test

import (
	"context"
	"encoding/json"
	"testing"
	"time"

	"prescreen.local/ps-627e9fc3d1/swim"
)

func TestMessageJSONRoundTrip(t *testing.T) {
	original := &swim.Message{
		Type:              swim.MessagePing,
		From:              "node-a",
		To:                "node-b",
		Seq:               42,
		SenderIncarnation: 7,
		Target:            "node-c",
		RelayTo:           "node-a",
		RelayOriginSeq:    9,
		OK:                true,
		Updates: []swim.Update{{
			ID:          "node-c",
			Incarnation: 3,
			State:       swim.StateSuspect,
			Reporter:    "node-a",
		}},
	}
	payload, err := json.Marshal(original)
	if err != nil {
		t.Fatal(err)
	}
	var decoded swim.Message
	if err := json.Unmarshal(payload, &decoded); err != nil {
		t.Fatal(err)
	}
	if decoded.Type != swim.MessagePing || decoded.From != "node-a" || decoded.To != "node-b" ||
		decoded.Seq != 42 || decoded.SenderIncarnation != 7 || decoded.Target != "node-c" ||
		decoded.RelayTo != "node-a" || decoded.RelayOriginSeq != 9 || !decoded.OK {
		t.Fatalf("envelope round trip mismatch: %+v", decoded)
	}
	if len(decoded.Updates) != 1 || decoded.Updates[0] != original.Updates[0] {
		t.Fatalf("update round trip mismatch: %+v", decoded.Updates)
	}
}

func TestUDPLoopbackPingAckAndPiggybackGossip(t *testing.T) {
	resolverA := swim.StaticResolver{}
	resolverB := swim.StaticResolver{}
	transportA, err := swim.NewUDPTransport("127.0.0.1:0", resolverA)
	if err != nil {
		t.Skipf("UDP sockets are unavailable in this sandbox: %v", err)
	}
	transportB, err := swim.NewUDPTransport("127.0.0.1:0", resolverB)
	if err != nil {
		t.Fatalf("create UDP B: %v", err)
	}
	defer transportA.Close()
	defer transportB.Close()

	resolverA["node-b"] = transportB.LocalAddr().String()
	resolverB["node-a"] = transportA.LocalAddr().String()

	cfgA := swim.DefaultConfig("node-a")
	cfgA.TickInterval = 2 * time.Millisecond
	cfgA.ProbeInterval = 20 * time.Millisecond
	cfgA.ProbeTimeout = 100 * time.Millisecond
	cfgA.IndirectTimeout = 100 * time.Millisecond
	cfgB := cfgA
	cfgB.SelfID = "node-b"

	engineA, err := swim.New(cfgA)
	if err != nil {
		t.Fatal(err)
	}
	engineB, err := swim.New(cfgB)
	if err != nil {
		t.Fatal(err)
	}
	engineA.SetTransport(transportA)
	engineB.SetTransport(transportB)
	engineA.AddPeer("node-b")
	engineB.AddPeer("node-a")

	ctx, cancel := context.WithTimeout(context.Background(), 8*time.Second)
	defer cancel()
	go func() { _ = transportA.Serve(ctx, engineA) }()
	go func() { _ = transportB.Serve(ctx, engineB) }()
	go func() { _ = engineA.Run(ctx) }()
	go func() { _ = engineB.Run(ctx) }()

	deadline := time.Now().Add(5 * time.Second)
	for time.Now().Before(deadline) {
		if engineA.Stats().AcksReceived > 0 && engineB.Stats().AcksReceived > 0 {
			break
		}
		time.Sleep(5 * time.Millisecond)
	}
	if engineA.Stats().AcksReceived == 0 || engineB.Stats().AcksReceived == 0 {
		t.Fatalf("UDP ping/ack did not converge: A=%+v B=%+v", engineA.Stats(), engineB.Stats())
	}

	engineA.Enqueue(&swim.Message{
		Type: swim.MessageGossip,
		From: "control-plane",
		To:   "node-a",
		Updates: []swim.Update{{
			ID:          "external-member",
			Incarnation: 7,
			State:       swim.StateAlive,
			Reporter:    "control-plane",
		}},
	})

	deadline = time.Now().Add(3 * time.Second)
	for time.Now().Before(deadline) {
		member, ok := engineB.MemberByID("external-member")
		if ok && member.Incarnation == 7 && member.State == swim.StateAlive {
			return
		}
		time.Sleep(5 * time.Millisecond)
	}
	member, _ := engineB.MemberByID("external-member")
	t.Fatalf("piggyback gossip did not reach B: %+v statsB=%+v", member, engineB.Stats())
}
