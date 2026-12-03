package homa

import (
	"bytes"
	"sort"
	"testing"
	"time"
)

var testEpoch = time.Unix(1700000000, 0)

func dataPacket(id MessageID, off uint64, total, unsched, sentThrough uint64, payload []byte, unscheduled bool) Packet {
	return Packet{
		Kind:              KindData,
		MessageID:         id,
		Offset:            off,
		Length:            uint64(len(payload)),
		MessageLength:     total,
		UnscheduledOffset: unsched,
		SentThrough:       sentThrough,
		Unscheduled:       unscheduled,
		Data:              payload,
	}
}

func payloadOfSize(n int) []byte {
	b := make([]byte, n)
	for i := range b {
		b[i] = byte(i*31 + 7)
	}
	return b
}

func TestReceiverReassemblesOutOfOrder(t *testing.T) {
	opts := ReceiverOptions{
		SegmentSize:         1024,
		WindowBytes:         128 * 1024,
		DisableAutoSchedule: true,
	}
	r := NewReceiver(opts)
	payload := payloadOfSize(8 * 1024)
	order := []int{5, 3, 7, 0, 1, 6, 2, 4}
	var completed *Message

	for _, seg := range order {
		off := uint64(seg * 1024)
		p := dataPacket(1, off, uint64(len(payload)), 2048, off+1024, payload[off:off+1024], seg < 2)
		out, err := r.HandlePacket(p, testEpoch)
		if err != nil {
			t.Fatalf("segment %d: %v", seg, err)
		}
		if out.Completed != nil {
			completed = out.Completed
		}
	}
	if completed == nil {
		t.Fatal("message did not complete")
	}
	if !bytes.Equal(completed.Data, payload) {
		t.Fatal("reassembled payload differs from original")
	}
	st := r.Stats()
	if st.MessagesCompleted != 1 || st.MessagesStarted != 1 {
		t.Fatalf("stats = %+v", st)
	}

	// A duplicate after completion must be accepted as harmless data and
	// must not complete a second message.
	p := dataPacket(1, 0, uint64(len(payload)), 2048, 8192, payload[:1024], true)
	before := r.Stats().DuplicateBytes
	if _, err := r.HandlePacket(p, testEpoch.Add(time.Millisecond)); err != nil {
		t.Fatalf("duplicate: %v", err)
	}
	if got := r.Stats().DuplicateBytes; got != before+1024 {
		t.Fatalf("duplicate bytes = %d, want %d", got, before+1024)
	}
}

func TestZeroLengthMessage(t *testing.T) {
	r := NewReceiver(ReceiverOptions{SegmentSize: 1024, WindowBytes: 4096})
	s := NewSender(SenderOptions{SegmentSize: 1024, UnscheduledLimit: 1024})
	if err := s.AddMessage(7, nil); err != nil {
		t.Fatal(err)
	}
	batch := s.NextPackets(testEpoch, 4)
	if len(batch) != 1 || batch[0].Length != 0 || !batch[0].Unscheduled {
		t.Fatalf("zero packet = %+v", batch)
	}
	out, err := r.HandlePacket(batch[0], testEpoch)
	if err != nil {
		t.Fatal(err)
	}
	if out.Completed == nil || out.Completed.ID != 7 || out.Completed.Length != 0 {
		t.Fatalf("completed = %+v", out.Completed)
	}
	if len(s.NextPackets(testEpoch, 4)) != 0 {
		t.Fatal("zero message emitted twice")
	}
}

func feedScheduledStart(r *Receiver, id MessageID, total uint64, at time.Time) {
	p := dataPacket(id, 0, total, 4096, 1024, payloadOfSize(1024), true)
	if _, err := r.HandlePacket(p, at); err != nil {
		panic(err)
	}
}

func grantTotals(pkts []Packet) map[MessageID]uint64 {
	m := make(map[MessageID]uint64)
	for _, p := range pkts {
		if p.Kind == KindGrant {
			m[p.MessageID] += p.Length
		}
	}
	return m
}

func TestReceiverSRPTAndPriorityTiers(t *testing.T) {
	opts := ReceiverOptions{
		SegmentSize:         1024,
		WindowBytes:         32 * 1024,
		Overcommit:          1,
		Priorities:          4,
		DisableAutoSchedule: true,
		BusyTimeout:         time.Hour,
	}
	r := NewReceiver(opts)
	sizes := []uint64{8 * 1024, 12 * 1024, 24 * 1024, 64 * 1024, 128 * 1024}
	for i, size := range sizes {
		feedScheduledStart(r, MessageID(i+1), size, testEpoch)
	}
	out := r.Schedule(testEpoch)
	total := uint64(0)
	lastPrio := -1
	var seen []MessageID
	for _, p := range out {
		if p.Kind != KindGrant {
			continue
		}
		total += p.Length
		if p.Priority < lastPrio {
			t.Fatalf("priority regressed: %d after %d", p.Priority, lastPrio)
		}
		lastPrio = p.Priority
		seen = append(seen, p.MessageID)
	}
	if total != 32*1024 {
		t.Fatalf("granted %d bytes, want %d", total, 32*1024)
	}
	if len(seen) != 3 {
		t.Fatalf("expected the three shortest messages to receive grants, got %v", seen)
	}
	if seen[0] != 1 || seen[1] != 2 || seen[2] != 3 {
		t.Fatalf("SRPT order = %v, want [1 2 3]", seen)
	}
	// The 8 KiB message has 4 KiB unscheduled, so it needs exactly 4 KiB.
	if got := grantTotals(out)[1]; got != 4*1024 {
		t.Fatalf("short message grant = %d, want %d", got, 4*1024)
	}
	if st := r.Stats(); st.GrantBytes != 32*1024 || st.GrantsIssued != 3 {
		t.Fatalf("stats = %+v", st)
	}
}

func runWindow(t *testing.T, overcommit float64) (total uint64, priorities []int) {
	t.Helper()
	opts := ReceiverOptions{
		SegmentSize:         1024,
		WindowBytes:         32 * 1024,
		Overcommit:          overcommit,
		Priorities:          8,
		MaxGrantPerMessage:  8 * 1024,
		DisableAutoSchedule: true,
		BusyTimeout:         time.Hour,
	}
	r := NewReceiver(opts)
	for i := 0; i < 10; i++ {
		feedScheduledStart(r, MessageID(i+1), 100*1024, testEpoch)
	}
	out := r.Schedule(testEpoch)
	for _, p := range out {
		if p.Kind == KindGrant {
			total += p.Length
			priorities = append(priorities, p.Priority)
		}
	}
	return total, priorities
}

func TestOvercommitExpandsGrantWindow(t *testing.T) {
	total1, prio1 := runWindow(t, 1.0)
	total2, prio2 := runWindow(t, 2.0)
	if total1 != 32*1024 {
		t.Fatalf("overcommit 1 granted %d, want %d", total1, 32*1024)
	}
	if total2 != 64*1024 {
		t.Fatalf("overcommit 2 granted %d, want %d", total2, 64*1024)
	}
	if total2 <= total1 {
		t.Fatalf("overcommit did not increase credit: %d then %d", total1, total2)
	}
	for _, p := range append(prio1, prio2...) {
		if p < 0 || p >= 8 {
			t.Fatalf("priority %d outside 0..7", p)
		}
	}
	// More overcommit should expose at least as many priority tiers.
	if distinct(prio2) < distinct(prio1) {
		t.Fatalf("tier coverage regressed: %v vs %v", prio1, prio2)
	}
}

func distinct(v []int) int {
	if len(v) == 0 {
		return 0
	}
	s := append([]int(nil), v...)
	sort.Ints(s)
	n := 1
	for i := 1; i < len(s); i++ {
		if s[i] != s[i-1] {
			n++
		}
	}
	return n
}

func TestBusyTimeoutReclaimsGhostGrant(t *testing.T) {
	opts := ReceiverOptions{
		SegmentSize:         1024,
		WindowBytes:         20 * 1024,
		Overcommit:          1,
		MaxGrantPerMessage:  8 * 1024,
		BusyTimeout:         100 * time.Millisecond,
		ResumeAfter:         100 * time.Millisecond,
		ResendTimeout:       time.Hour,
		DisableAutoSchedule: true,
	}
	r := NewReceiver(opts)
	feedScheduledStart(r, 1, 20*1024, testEpoch)
	first := r.Schedule(testEpoch)
	if got := grantTotals(first)[1]; got != 8*1024 {
		t.Fatalf("A initial grant = %d, want %d", got, 8*1024)
	}

	feedScheduledStart(r, 2, 20*1024, testEpoch.Add(60*time.Millisecond))

	before := r.Stats()
	out := r.Poll(testEpoch.Add(150 * time.Millisecond))
	after := r.Stats()
	if after.BusyReclaims != before.BusyReclaims+1 {
		t.Fatalf("busy reclaims %d -> %d", before.BusyReclaims, after.BusyReclaims)
	}
	if after.ReclaimedGrantBytes != before.ReclaimedGrantBytes+8*1024 {
		t.Fatalf("reclaimed %d, want %d", after.ReclaimedGrantBytes-before.ReclaimedGrantBytes, 8*1024)
	}
	stA, _ := r.Status(1)
	if !stA.Suspended || stA.OutstandingGrant != 0 {
		t.Fatalf("A status after reclaim = %+v", stA)
	}
	if stA.GrantedOffset != 4096 {
		t.Fatalf("A granted offset after revoke = %d, want 4096", stA.GrantedOffset)
	}
	var revoked, grantedB uint64
	for _, p := range out {
		switch {
		case p.Kind == KindRevoke && p.MessageID == 1:
			revoked += p.Length
		case p.Kind == KindGrant && p.MessageID == 2:
			grantedB += p.Length
		}
	}
	if revoked != 8*1024 {
		t.Fatalf("revoked bytes = %d, want %d", revoked, 8*1024)
	}
	if grantedB != 8*1024 {
		t.Fatalf("B grant after reclaim = %d, want %d", grantedB, 8*1024)
	}

	// A data packet representing in-flight data or a resumed sender must
	// wake the message immediately.
	p := dataPacket(1, 4096, 20*1024, 4096, 5120, payloadOfSize(1024), false)
	if _, err := r.HandlePacket(p, testEpoch.Add(200*time.Millisecond)); err != nil {
		t.Fatalf("A resume: %v", err)
	}
	stA, _ = r.Status(1)
	if stA.Suspended {
		t.Fatal("A remained suspended after data arrived")
	}
}

func TestLateGrantDoesNotTriggerBusyReclaim(t *testing.T) {
	opts := ReceiverOptions{
		SegmentSize:         1024,
		WindowBytes:         8 * 1024,
		Overcommit:          1,
		BusyTimeout:         2 * time.Second,
		ResendTimeout:       time.Hour,
		DisableAutoSchedule: true,
	}
	r := NewReceiver(opts)
	feedScheduledStart(r, 1, 12*1024, testEpoch)
	feedScheduledStart(r, 2, 20*1024, testEpoch)
	first := r.Schedule(testEpoch)
	if got := grantTotals(first)[1]; got != 8*1024 {
		t.Fatalf("A grant = %d, want 8KiB", got)
	}
	if got := grantTotals(first)[2]; got != 0 {
		t.Fatalf("B should have no grant yet, got %d", got)
	}

	// A finally moves 8 KiB of scheduled data nearly two seconds later.
	for off := uint64(4096); off < 12288; off += 1024 {
		p := dataPacket(1, off, 12*1024, 4096, off+1024, payloadOfSize(1024), false)
		if _, err := r.HandlePacket(p, testEpoch.Add(1900*time.Millisecond)); err != nil {
			t.Fatal(err)
		}
	}
	out := r.Poll(testEpoch.Add(1900 * time.Millisecond))
	if got := grantTotals(out)[2]; got != 8*1024 {
		t.Fatalf("late B grant = %d, want 8KiB", got)
	}
	stB, _ := r.Status(2)
	if stB.Suspended {
		t.Fatal("B suspended immediately after its first grant")
	}
	if stB.GrantedOffset != 12288 {
		t.Fatalf("B granted offset = %d, want 12288", stB.GrantedOffset)
	}

	// One BusyTimeout after B's *grant* (not after its original packet)
	// would be 2.0s; the grant must get its full response window.
	r.Poll(testEpoch.Add(2000 * time.Millisecond))
	stB, _ = r.Status(2)
	if stB.Suspended {
		t.Fatal("B was reclaimed before its grant response window elapsed")
	}
	if st := r.Stats(); st.BusyReclaims != 0 {
		t.Fatalf("unexpected reclaims: %+v", st)
	}
}

func TestResendRepairsLostUnscheduledPacket(t *testing.T) {
	opts := ReceiverOptions{
		SegmentSize:         1024,
		WindowBytes:         64 * 1024,
		ResendTimeout:       30 * time.Millisecond,
		BusyTimeout:         time.Hour,
		DisableAutoSchedule: true,
	}
	r := NewReceiver(opts)
	s := NewSender(SenderOptions{SegmentSize: 1024, UnscheduledLimit: 4096})
	if err := s.AddMessage(1, payloadOfSize(8192)); err != nil {
		t.Fatal(err)
	}
	first := s.NextPackets(testEpoch, 16)
	if len(first) != 4 {
		t.Fatalf("initial packets = %d, want 4", len(first))
	}
	var lost *Packet
	for i := range first {
		if first[i].Offset == 2048 {
			lost = &first[i]
			continue
		}
		if _, err := r.HandlePacket(first[i], testEpoch); err != nil {
			t.Fatalf("deliver: %v", err)
		}
	}
	if lost == nil {
		t.Fatal("did not find segment to drop")
	}
	out := r.Poll(testEpoch.Add(40 * time.Millisecond))
	var rr []Packet
	for _, p := range out {
		if p.Kind == KindResend {
			rr = append(rr, p)
		}
	}
	if len(rr) != 1 || rr[0].Offset != 2048 || rr[0].Length != 1024 {
		t.Fatalf("resend requests = %+v, want one [2048,3072)", rr)
	}
	for _, p := range out {
		if err := s.HandlePacket(p, testEpoch.Add(40*time.Millisecond)); err != nil {
			t.Fatalf("sender resend: %v", err)
		}
	}
	_ = lost

	// The batch starts with the repair, then continues with scheduled
	// segments allowed by the grant delivered in the same poll.
	batch := s.NextPackets(testEpoch.Add(40*time.Millisecond), 64)
	if len(batch) == 0 {
		t.Fatalf("sender produced no repair batch; status=%+v", mustStatus(t, r, 1))
	}
	retrans := batch[:1]
	if len(retrans) != 1 || !retrans[0].Retransmit || retrans[0].Offset != 2048 {
		t.Fatalf("retransmit packet = %+v", retrans)
	}
	var completed *Message
	for _, p := range batch {
		out, err := r.HandlePacket(p, testEpoch.Add(40*time.Millisecond))
		if err != nil {
			t.Fatal(err)
		}
		if out.Completed != nil {
			completed = out.Completed
		}
	}
	if completed == nil {
		t.Fatalf("message did not complete; status=%+v", mustStatus(t, r, 1))
	}
}

func mustStatus(t *testing.T, r *Receiver, id MessageID) MessageStatus {
	t.Helper()
	st, ok := r.Status(id)
	if !ok {
		t.Fatalf("message %d missing", id)
	}
	return st
}

func TestResendRepairsLostScheduledPacket(t *testing.T) {
	opts := ReceiverOptions{
		SegmentSize:         1024,
		WindowBytes:         64 * 1024,
		ResendTimeout:       30 * time.Millisecond,
		BusyTimeout:         time.Hour,
		DisableAutoSchedule: true,
	}
	r := NewReceiver(opts)
	s := NewSender(SenderOptions{SegmentSize: 1024, UnscheduledLimit: 4096})
	if err := s.AddMessage(1, payloadOfSize(8192)); err != nil {
		t.Fatal(err)
	}
	for _, p := range s.NextPackets(testEpoch, 16) {
		if _, err := r.HandlePacket(p, testEpoch); err != nil {
			t.Fatal(err)
		}
	}
	for _, p := range r.Poll(testEpoch) {
		if err := s.HandlePacket(p, testEpoch); err != nil {
			t.Fatal(err)
		}
	}
	scheduled := s.NextPackets(testEpoch, 16)
	if len(scheduled) != 4 {
		t.Fatalf("scheduled packets = %d, want 4", len(scheduled))
	}
	var lostOffset uint64 = ^uint64(0)
	for _, p := range scheduled {
		if p.Offset == 6144 {
			lostOffset = p.Offset
			continue
		}
		if _, err := r.HandlePacket(p, testEpoch); err != nil {
			t.Fatal(err)
		}
	}
	if lostOffset == ^uint64(0) {
		t.Fatal("did not find scheduled packet to drop")
	}
	tLost := testEpoch.Add(40 * time.Millisecond)
	out := r.Poll(tLost)
	var requests []Packet
	for _, p := range out {
		if p.Kind == KindResend {
			requests = append(requests, p)
		}
	}
	if len(requests) != 1 || requests[0].Offset != 6144 || requests[0].Length != 1024 {
		t.Fatalf("resend requests = %+v", requests)
	}
	for _, p := range requests {
		if err := s.HandlePacket(p, tLost); err != nil {
			t.Fatal(err)
		}
	}
	var completed *Message
	for _, p := range s.NextPackets(tLost, 16) {
		if !p.Retransmit {
			t.Fatalf("expected retransmission, got %+v", p)
		}
		res, err := r.HandlePacket(p, tLost)
		if err != nil {
			t.Fatal(err)
		}
		if res.Completed != nil {
			completed = res.Completed
		}
	}
	if completed == nil || !bytes.Equal(completed.Data, payloadOfSize(8192)) {
		t.Fatalf("message did not reassemble; status=%+v", mustStatus(t, r, 1))
	}
}

func TestScheduledGrantBoundedEmissionAndRevoke(t *testing.T) {
	s := NewSender(SenderOptions{SegmentSize: 1024, UnscheduledLimit: 4096})
	if err := s.AddMessage(1, payloadOfSize(12*1024)); err != nil {
		t.Fatal(err)
	}
	unscheduled := s.NextPackets(testEpoch, 32)
	if len(unscheduled) != 4 {
		t.Fatalf("unscheduled packets = %d, want 4", len(unscheduled))
	}
	for _, p := range unscheduled {
		if !p.Unscheduled {
			t.Fatalf("unexpected scheduled packet before grant: %+v", p)
		}
	}
	if got := s.NextPackets(testEpoch, 32); len(got) != 0 {
		t.Fatalf("emitted without grants: %+v", got)
	}

	if err := s.HandlePacket(Packet{Kind: KindGrant, MessageID: 1, Offset: 4096, Length: 2048, Priority: 0}, testEpoch); err != nil {
		t.Fatal(err)
	}
	cap1, _ := s.GrantedOffset(1)
	if cap1 != 6144 {
		t.Fatalf("granted offset = %d, want 6144", cap1)
	}
	batch := s.NextPackets(testEpoch, 32)
	if len(batch) != 2 {
		t.Fatalf("scheduled packets = %d, want 2", len(batch))
	}
	for _, p := range batch {
		if p.Unscheduled || p.Retransmit {
			t.Fatalf("bad scheduled packet: %+v", p)
		}
		if p.Offset+p.Length > cap1 {
			t.Fatalf("packet end %d exceeds grantedOffset %d", p.Offset+p.Length, cap1)
		}
	}

	// Extend the cap and emit the next increment.
	if err := s.HandlePacket(Packet{Kind: KindGrant, MessageID: 1, Offset: 6144, Length: 1024, Priority: 2}, testEpoch); err != nil {
		t.Fatal(err)
	}
	cap2, _ := s.GrantedOffset(1)
	if cap2 != 7168 {
		t.Fatalf("granted offset = %d, want 7168", cap2)
	}
	batch = s.NextPackets(testEpoch, 32)
	if len(batch) != 1 || batch[0].Offset+batch[0].Length > cap2 {
		t.Fatalf("bad extension batch: %+v", batch)
	}

	// Revoke everything above the unscheduled prefix: no further scheduled
	// bytes may leave, and the exposed cap must drop.
	if err := s.HandlePacket(Packet{Kind: KindRevoke, MessageID: 1, Offset: 4096, Length: 3072}, testEpoch); err != nil {
		t.Fatal(err)
	}
	if cap3, _ := s.GrantedOffset(1); cap3 != 4096 {
		t.Fatalf("granted offset after revoke = %d, want 4096", cap3)
	}
	if got := s.NextPackets(testEpoch, 32); len(got) != 0 {
		t.Fatalf("emitted after revoke: %+v", got)
	}

	// Re-granting from the new cap resumes the stream.
	if err := s.HandlePacket(Packet{Kind: KindGrant, MessageID: 1, Offset: 4096, Length: 4096, Priority: 0}, testEpoch); err != nil {
		t.Fatal(err)
	}
	cap4, _ := s.GrantedOffset(1)
	resumed := s.NextPackets(testEpoch, 32)
	if len(resumed) != 1 || resumed[0].Offset != 7168 {
		t.Fatalf("resumed packets = %+v, want one at 7168", resumed)
	}
	for _, p := range resumed {
		if p.Offset+p.Length > cap4 {
			t.Fatalf("resumed end %d exceeds cap %d", p.Offset+p.Length, cap4)
		}
	}
}
