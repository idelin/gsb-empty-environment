package homa

import (
	"sort"
	"testing"
	"time"
)

func TestMixedWorkloadSRPTTailAndNoDeadlock(t *testing.T) {
	receiver := NewReceiver(ReceiverOptions{
		SegmentSize:         1024,
		WindowBytes:         64 * 1024,
		Overcommit:          2,
		Priorities:          8,
		BusyTimeout:         500 * time.Millisecond,
		ResendTimeout:       time.Hour,
		DisableAutoSchedule: true,
	})
	sender := NewSender(SenderOptions{SegmentSize: 1024, UnscheduledLimit: 4096})

	nextID := MessageID(1)
	add := func(size int) MessageID {
		id := nextID
		nextID++
		payload := make([]byte, size)
		for i := range payload {
			payload[i] = byte(i*13 + int(id))
		}
		if err := sender.AddMessage(id, payload); err != nil {
			t.Fatalf("add message: %v", err)
		}
		return id
	}

	smallIDs := make([]MessageID, 0, 260)
	for i := 0; i < 120; i++ {
		size := 1024 + (i*791)%(15*1024)
		smallIDs = append(smallIDs, add(size))
	}
	largeIDs := make([]MessageID, 0, 3)
	for i := 0; i < 3; i++ {
		largeIDs = append(largeIDs, add(2*1024*1024))
	}

	type result struct {
		round int
		size  int
	}
	done := make(map[MessageID]result)
	smallDone := make([]int, 0, len(smallIDs))
	t0 := testEpoch

	const maxRounds = 20000
	round := 0
	for ; round < maxRounds; round++ {
		now := t0.Add(time.Duration(round) * time.Millisecond)

		// Keep injecting short RPCs for the first 20 rounds: this is the
		// long-tail condition that can starve a large flow under plain
		// SRPT if reclaim or priority handling is wrong.
		if round < 20 {
			for j := 0; j < 8; j++ {
				size := 1024 + ((round*8+j)*613)%(7*1024)
				id := add(size)
				smallIDs = append(smallIDs, id)
			}
		}

		packets := sender.NextPackets(now, 128)
		for _, p := range packets {
			out, err := receiver.HandlePacket(p, now)
			if err != nil {
				t.Fatalf("round %d handle %+v: %v", round, p, err)
			}
			if out.Completed != nil {
				done[out.Completed.ID] = result{round: round, size: len(out.Completed.Data)}
			}
			for _, q := range out.Outbound {
				if err := sender.HandlePacket(q, now); err != nil {
					t.Fatalf("round %d outbound %+v: %v", round, q, err)
				}
			}
		}

		for _, p := range receiver.Poll(now) {
			if err := sender.HandlePacket(p, now); err != nil {
				t.Fatalf("round %d poll %+v: %v", round, p, err)
			}
		}

		if sender.Pending() == 0 && len(done) == len(smallIDs)+len(largeIDs) {
			round++
			break
		}
	}
	if round >= maxRounds {
		t.Fatalf("deadlock: %d/%d messages complete after %d rounds",
			len(done), len(smallIDs)+len(largeIDs), maxRounds)
	}
	if sender.Pending() != 0 {
		t.Fatalf("sender still pending %d messages", sender.Pending())
	}

	for _, id := range smallIDs {
		r, ok := done[id]
		if !ok {
			t.Fatalf("small message %d did not complete", id)
		}
		smallDone = append(smallDone, r.round)
	}
	sort.Ints(smallDone)
	if len(smallDone) == 0 {
		t.Fatal("no small completions")
	}
	p50 := smallDone[len(smallDone)*50/100]
	p99 := smallDone[len(smallDone)*99/100]

	firstLarge := maxRounds
	for _, id := range largeIDs {
		r, ok := done[id]
		if !ok {
			t.Fatalf("large message %d did not complete", id)
		}
		if r.round < firstLarge {
			firstLarge = r.round
		}
	}

	t.Logf("small p50=%d p99=%d max=%d, first large=%d, rounds=%d, grants=%d bytes=%d",
		p50, p99, smallDone[len(smallDone)-1], firstLarge, round,
		receiver.Stats().GrantsIssued, receiver.Stats().GrantBytes)

	if p99 >= firstLarge {
		t.Fatalf("SRPT tail not protected: small p99=%d, first large=%d", p99, firstLarge)
	}
	if smallDone[len(smallDone)-1] >= firstLarge {
		t.Fatalf("a short message outlived a large flow: max small=%d, first large=%d",
			smallDone[len(smallDone)-1], firstLarge)
	}
	if p99 > 3*p50+20 {
		t.Fatalf("short-flow tail too wide: p50=%d p99=%d", p50, p99)
	}
}

func TestAllMessagesLargeNoDeadlock(t *testing.T) {
	receiver := NewReceiver(ReceiverOptions{
		SegmentSize:         2048,
		WindowBytes:         32 * 1024,
		Overcommit:          1.5,
		Priorities:          8,
		BusyTimeout:         time.Second,
		ResendTimeout:       time.Hour,
		DisableAutoSchedule: true,
	})
	sender := NewSender(SenderOptions{SegmentSize: 2048, UnscheduledLimit: 8192})
	const n = 12
	for i := 0; i < n; i++ {
		id := MessageID(i + 1)
		if err := sender.AddMessageSize(id, 200*1024); err != nil {
			t.Fatal(err)
		}
	}
	t0 := testEpoch
	completed := 0
	for round := 0; round < 5000; round++ {
		now := t0.Add(time.Duration(round) * time.Millisecond)
		for _, p := range sender.NextPackets(now, 256) {
			out, err := receiver.HandlePacket(p, now)
			if err != nil {
				t.Fatal(err)
			}
			if out.Completed != nil {
				completed++
			}
			for _, q := range out.Outbound {
				if err := sender.HandlePacket(q, now); err != nil {
					t.Fatal(err)
				}
			}
		}
		for _, p := range receiver.Poll(now) {
			if err := sender.HandlePacket(p, now); err != nil {
				t.Fatal(err)
			}
		}
		if completed == n {
			break
		}
	}
	if completed != n {
		t.Fatalf("completed %d/%d messages", completed, n)
	}
	st := receiver.Stats()
	if st.GrantBytes == 0 || st.OutstandingGrantBytes != 0 {
		t.Fatalf("receiver stats = %+v", st)
	}
	if st.BusyReclaims != 0 {
		t.Fatalf("unexpected busy reclaims: %+v", st)
	}
}

func TestStalledSenderReclaimThenResume(t *testing.T) {
	r := NewReceiver(ReceiverOptions{
		SegmentSize:         1024,
		WindowBytes:         20 * 1024,
		Overcommit:          1,
		Priorities:          4,
		MaxGrantPerMessage:  8 * 1024,
		BusyTimeout:         100 * time.Millisecond,
		ResumeAfter:         100 * time.Millisecond,
		ResendTimeout:       time.Hour,
		DisableAutoSchedule: true,
	})
	a := NewSender(SenderOptions{SegmentSize: 1024, UnscheduledLimit: 4096})
	b := NewSender(SenderOptions{SegmentSize: 1024, UnscheduledLimit: 4096})
	if err := a.AddMessage(1, payloadOfSize(20*1024)); err != nil {
		t.Fatal(err)
	}
	if err := b.AddMessage(2, payloadOfSize(20*1024)); err != nil {
		t.Fatal(err)
	}

	done := map[MessageID]bool{}
	route := func(p Packet, now time.Time) {
		var err error
		switch p.MessageID {
		case 1:
			err = a.HandlePacket(p, now)
		case 2:
			err = b.HandlePacket(p, now)
		default:
			t.Fatalf("unexpected outbound packet for message %d", p.MessageID)
		}
		if err != nil {
			t.Fatalf("route %+v: %v", p, err)
		}
	}
	deliver := func(s *Sender, now time.Time) {
		for _, p := range s.NextPackets(now, 64) {
			out, err := r.HandlePacket(p, now)
			if err != nil {
				t.Fatalf("deliver %+v: %v", p, err)
			}
			if out.Completed != nil {
				done[out.Completed.ID] = true
			}
			for _, q := range out.Outbound {
				route(q, now)
			}
		}
	}

	t0 := testEpoch
	const stallFrom = 1 * time.Millisecond
	const resumeAt = 200 * time.Millisecond
	var reclaimed bool
	for ms := 0; ms < 2000; ms++ {
		now := t0.Add(time.Duration(ms) * time.Millisecond)
		if now.Before(t0.Add(stallFrom)) || !now.Before(t0.Add(resumeAt)) {
			deliver(a, now)
		}
		deliver(b, now)

		for _, p := range r.Poll(now) {
			if p.Kind == KindRevoke && p.MessageID == 1 {
				reclaimed = true
			}
			route(p, now)
		}
		if done[1] && done[2] {
			break
		}
	}
	if !done[1] || !done[2] {
		t.Fatalf("messages did not recover: done=%v stats=%+v", done, r.Stats())
	}
	if !reclaimed {
		t.Fatalf("stalled sender was never revoked: %+v", r.Stats())
	}
	st := r.Stats()
	if st.BusyReclaims == 0 || st.RevokedGrantBytes == 0 {
		t.Fatalf("reclaim stats = %+v", st)
	}
}
