package rack

import (
	"testing"
	"time"
)

var testEpoch = time.Unix(1_700_000_000, 0)

func at(ms int) time.Time {
	return testEpoch.Add(time.Duration(ms) * time.Millisecond)
}

func containsSegment(segs []*Segment, want *Segment) bool {
	for _, s := range segs {
		if s == want {
			return true
		}
	}
	return false
}

func newDetectorWithRTT(t *testing.T, rtt time.Duration) *Detector {
	t.Helper()
	d := New(DefaultConfig())
	d.SetRTT(rtt, rtt)
	return d
}

func TestRACKLossDetectionUsesSendOrder(t *testing.T) {
	d := New(DefaultConfig())

	// Establish RACK state and min_rtt with a clean exchange.
	probe := d.Send(1_000, 1_100, at(0))
	res := d.OnACKOnly(1_100, at(100))
	if !containsSegment(res.Acked, probe) {
		t.Fatalf("initial cumulative ACK did not acknowledge the probe segment")
	}
	state := d.State()
	if !state.XmitTS.Equal(at(0)) || state.EndSeq != 1_100 {
		t.Fatalf("unexpected initial RACK state: %+v", state)
	}
	if state.RTT != 100*time.Millisecond {
		t.Fatalf("RACK.rtt = %v, want 100ms", state.RTT)
	}

	// A is sent before B.  SACK of B must make A detectable purely by time.
	a := d.Send(1_100, 1_200, at(200))
	b := d.Send(1_200, 1_300, at(210))
	res = d.OnSACK([]SACKBlock{{Start: 1_200, End: 1_300}}, at(220))

	if !containsSegment(res.Delivered, b) {
		t.Fatalf("SACKed segment B was not reported as delivered")
	}
	if !containsSegment(res.Lost, a) {
		t.Fatalf("RACK did not declare the earlier-sent unsacked segment A lost: %+v", res.Lost)
	}
	if !a.Lost {
		t.Fatalf("segment A lost flag is false after RACK detection")
	}
	state = d.State()
	if !state.XmitTS.Equal(at(210)) || state.EndSeq != 1_300 {
		t.Fatalf("RACK state did not advance to B: %+v", state)
	}
	if !d.InRecovery() {
		t.Fatalf("detector should enter loss recovery after declaring a loss")
	}
}

func TestRACKTieBreakByEndSeq(t *testing.T) {
	d := New(DefaultConfig())
	d.SetRTT(100*time.Millisecond, 100*time.Millisecond)

	a := d.Send(100, 200, at(0))
	b := d.Send(200, 300, at(0))
	res := d.OnACKOnly(300, at(100))
	if len(res.Acked) != 2 {
		t.Fatalf("cumulative ACK covered %d segments, want 2", len(res.Acked))
	}
	state := d.State()
	if !state.XmitTS.Equal(at(0)) || state.EndSeq != 300 {
		t.Fatalf("equal xmit_ts must be ordered by end_seq, got %+v", state)
	}
	_ = b

	// Equal transmission times do not exceed any non-negative reordering
	// window, so the lower end_seq is not declared lost solely by tie-break.
	d2 := New(DefaultConfig())
	d2.SetRTT(100*time.Millisecond, 100*time.Millisecond)
	a2 := d2.Send(100, 200, at(0))
	b2 := d2.Send(200, 300, at(0))
	res = d2.OnSACK([]SACKBlock{{Start: 200, End: 300}}, at(100))
	if containsSegment(res.Lost, a2) {
		t.Fatalf("segment with equal xmit_ts must not be declared lost by the time rule")
	}
	if !b2.Sacked {
		t.Fatalf("SACKed segment was not marked")
	}
	_ = a
}

func TestRetransmissionAmbiguityFilter(t *testing.T) {
	d := New(DefaultConfig())
	first := d.Send(0, 100, at(0))
	d.OnACKOnly(100, at(100)) // min_rtt = 100ms
	before := d.State()
	_ = first

	seg := d.Send(100, 200, at(1_000))
	d.Retransmit(seg, at(1_100))

	// The ACK arrives only 50ms after the retransmission.  It therefore
	// refers to the original transmission and must not move RACK.xmit_ts.
	res := d.OnACKOnly(200, at(1_150))
	if !containsSegment(res.Acked, seg) {
		t.Fatalf("ambiguous ACK did not acknowledge the segment")
	}
	after := d.State()
	if !after.XmitTS.Equal(before.XmitTS) || after.EndSeq != before.EndSeq {
		t.Fatalf("ambiguous ACK advanced RACK state: before=%+v after=%+v", before, after)
	}
	if after.ReoWndIncr != 0 {
		t.Fatalf("ambiguous ACK unexpectedly produced reordering evidence")
	}

	// A later retransmission whose ACK takes at least min_rtt is unambiguous
	// and is allowed to advance RACK.
	seg2 := d.Send(200, 300, at(2_000))
	d.Retransmit(seg2, at(2_100))
	res = d.OnACKOnly(300, at(2_250)) // 150ms after retransmission
	if !containsSegment(res.Acked, seg2) {
		t.Fatalf("unambiguous ACK did not acknowledge the segment")
	}
	after = d.State()
	if !after.XmitTS.Equal(at(2_100)) || after.EndSeq != 300 {
		t.Fatalf("unambiguous retransmission ACK did not advance RACK: %+v", after)
	}
	if after.RTT != 150*time.Millisecond {
		t.Fatalf("RACK.rtt = %v, want 150ms", after.RTT)
	}
}

func TestRetransmittedPacketLostAgainWithoutRTO(t *testing.T) {
	d := New(DefaultConfig())
	d.SetRTT(100*time.Millisecond, 100*time.Millisecond)

	a := d.Send(100, 200, at(1_000))
	b := d.Send(200, 300, at(1_010))

	// SACKing B proves A was sent earlier and was not delivered.
	res := d.OnSACK([]SACKBlock{{Start: 200, End: 300}}, at(1_020))
	if !containsSegment(res.Lost, a) {
		t.Fatalf("first loss of A was not detected")
	}

	d.Retransmit(a, at(1_030))
	if a.Lost {
		t.Fatalf("retransmission did not clear the lost flag")
	}
	if !a.Retransmitted || a.XmitCount != 2 {
		t.Fatalf("retransmission state not recorded: %+v", a)
	}

	// The retransmission is itself lost.  A newer SACK must still expose it
	// by transmission-time order, with no RTO involvement.
	c := d.Send(300, 400, at(1_040))
	res = d.OnSACK([]SACKBlock{{Start: 300, End: 400}}, at(1_050))
	if !containsSegment(res.Delivered, c) {
		t.Fatalf("newest segment C was not delivered by SACK")
	}
	if !containsSegment(res.Lost, a) {
		t.Fatalf("lost retransmission of A was not detected again without RTO: %+v", res.Lost)
	}
	if a.XmitCount != 2 {
		t.Fatalf("second loss detection changed transmission count to %d", a.XmitCount)
	}
	if d.RetransmissionCount() != 1 {
		t.Fatalf("retransmission count = %d, want 1", d.RetransmissionCount())
	}
	_ = b
}

func TestDSACKGrowsReorderingWindowInSteps(t *testing.T) {
	d := New(DefaultConfig())
	d.SetRTT(100*time.Millisecond, 100*time.Millisecond)
	if d.ReoWnd() != 0 {
		t.Fatalf("initial reordering window = %v, want 0", d.ReoWnd())
	}

	want := []time.Duration{
		25 * time.Millisecond,
		50 * time.Millisecond,
		75 * time.Millisecond,
		100 * time.Millisecond, // capped at SRTT
		100 * time.Millisecond, // still capped
	}
	for i, w := range want {
		d.OnDSACK(SACKBlock{Start: 0, End: 100}, at(100*(i+1)))
		if got := d.ReoWnd(); got != w {
			t.Fatalf("after DSACK %d reo_wnd = %v, want %v", i+1, got, w)
		}
	}
	st := d.State()
	if st.ReoWndIncr != 5 {
		t.Fatalf("reo_wnd_incr = %d, want 5", st.ReoWndIncr)
	}
}

func TestReorderingWindowIncrementCap(t *testing.T) {
	cfg := DefaultConfig()
	cfg.MaxReoWndIncr = 3
	d := New(cfg)
	d.SetRTT(100*time.Millisecond, 100*time.Millisecond)

	for i := 0; i < 8; i++ {
		d.OnDSACK(SACKBlock{Start: 0, End: 100}, at(10*(i+1)))
	}
	st := d.State()
	if st.ReoWndIncr != 3 {
		t.Fatalf("reo_wnd_incr = %d, want configured cap 3", st.ReoWndIncr)
	}
	if st.ReoWnd != 75*time.Millisecond {
		t.Fatalf("reo_wnd = %v, want min(SRTT/4*3, SRTT) = 75ms", st.ReoWnd)
	}
}

func TestDSACKClassification(t *testing.T) {
	dsack, normal := splitDSACK(50, []SACKBlock{
		{Start: 100, End: 200},
		{Start: 80, End: 300},
	})
	if len(dsack) != 1 || dsack[0] != (SACKBlock{Start: 100, End: 200}) {
		t.Fatalf("contained first block was not classified as DSACK: %+v", dsack)
	}
	if len(normal) != 1 || normal[0] != (SACKBlock{Start: 80, End: 300}) {
		t.Fatalf("second block was not kept as a normal SACK: %+v", normal)
	}

	dsack, normal = splitDSACK(200, []SACKBlock{{Start: 100, End: 150}})
	if len(dsack) != 1 || len(normal) != 0 {
		t.Fatalf("block below cumulative ACK was not classified as DSACK: dsack=%+v normal=%+v", dsack, normal)
	}
}

func TestConfigDefaults(t *testing.T) {
	cfg := Config{}.withDefaults()
	if cfg.DupThresh != 3 {
		t.Fatalf("DupThresh = %d, want 3", cfg.DupThresh)
	}
	if cfg.WCDelAckT != 200*time.Millisecond {
		t.Fatalf("WCDelAckT = %v, want 200ms", cfg.WCDelAckT)
	}
	if cfg.InitialRTO != time.Second {
		t.Fatalf("InitialRTO = %v, want 1s", cfg.InitialRTO)
	}
	if cfg.MaxReoWndIncr != 16 || cfg.ReoWndDecrAfter != 4 || cfg.MaxTLPProbes != 2 {
		t.Fatalf("unexpected defaults: %+v", cfg)
	}
}

func TestOutOfOrderDeliveryGrowsReorderingWindow(t *testing.T) {
	d := New(DefaultConfig())
	d.SetRTT(100*time.Millisecond, 100*time.Millisecond)
	for i := 0; i < 4; i++ {
		d.OnDSACK(SACKBlock{Start: 0, End: 100}, at(10*(i+1)))
	}
	before := d.State()
	if before.ReoWndIncr != 4 {
		t.Fatalf("setup reo_wnd_incr = %d, want 4", before.ReoWndIncr)
	}

	a := d.Send(100, 200, at(1_000))
	b := d.Send(200, 300, at(1_050))

	// B arrives first and advances RACK.
	d.OnSACK([]SACKBlock{{Start: b.Seq, End: b.EndSeq}}, at(1_060))
	if a.Lost {
		t.Fatalf("A must not be lost: its send-time difference is inside reo_wnd")
	}

	// A then arrives.  It was sent before B, so its delivery is direct
	// evidence of reordering and must grow the window one more step.
	res := d.OnSACK([]SACKBlock{{Start: a.Seq, End: a.EndSeq}}, at(1_070))
	if !res.Reordered {
		t.Fatalf("out-of-order delivery was not reported as reordering")
	}
	after := d.State()
	if after.ReoWndIncr != 5 {
		t.Fatalf("reo_wnd_incr = %d after out-of-order delivery, want 5", after.ReoWndIncr)
	}
	if after.ReoWnd > 100*time.Millisecond {
		t.Fatalf("reo_wnd = %v exceeds SRTT cap", after.ReoWnd)
	}
}

func TestSACKOfEarlierLostSegmentIsReorderingEvidence(t *testing.T) {
	d := newDetectorWithRTT(t, 100*time.Millisecond)

	a := d.Send(100, 200, at(1_000))
	b := d.Send(200, 300, at(1_010))
	res := d.OnSACK([]SACKBlock{{Start: b.Seq, End: b.EndSeq}}, at(1_020))
	if !containsSegment(res.Lost, a) {
		t.Fatalf("A was not declared lost before the reordering evidence")
	}

	// A's original transmission arrives late.  A SACK for it without a
	// retransmission is direct proof that the loss declaration was spurious.
	res = d.OnSACK([]SACKBlock{{Start: a.Seq, End: a.EndSeq}}, at(1_100))
	if !res.Reordered || len(res.Delivered) != 1 {
		t.Fatalf("late SACK of A was not reported as reordering")
	}
	if !a.Sacked || a.Lost {
		t.Fatalf("late SACK did not clear A's lost state: %+v", a)
	}
	if got := d.State().ReoWndIncr; got != 1 {
		t.Fatalf("reo_wnd_incr = %d after spurious loss, want 1", got)
	}
	if d.ReoWnd() <= 0 {
		t.Fatalf("reo_wnd did not grow after a spurious loss")
	}
}

func TestReorderingWindowFallsAfterCleanRecoveries(t *testing.T) {
	cfg := DefaultConfig()
	cfg.ReoWndDecrAfter = 2
	d := New(cfg)
	d.SetRTT(100*time.Millisecond, 100*time.Millisecond)

	for i := 0; i < 4; i++ {
		d.OnDSACK(SACKBlock{Start: 0, End: 100}, at(100*(i+1)))
	}
	if got := d.ReoWnd(); got != 100*time.Millisecond {
		t.Fatalf("inflation failed: reo_wnd = %v, want 100ms", got)
	}

	runCleanRecovery := func(cycle int) {
		baseMS := 10_000 + cycle*1_000
		a := d.Send(uint32(baseMS), uint32(baseMS+100), at(baseMS))
		b := d.Send(uint32(baseMS+100), uint32(baseMS+200), at(baseMS+150))
		res := d.OnSACK([]SACKBlock{{Start: b.Seq, End: b.EndSeq}}, at(baseMS+250))
		if !containsSegment(res.Lost, a) {
			t.Fatalf("cycle %d: A was not declared lost", cycle)
		}
		d.Retransmit(a, at(baseMS+260))
		res = d.OnACKOnly(b.EndSeq, at(baseMS+360))
		if d.InRecovery() {
			t.Fatalf("cycle %d: recovery did not end after cumulative ACK", cycle)
		}
		if res.Reordered {
			t.Fatalf("cycle %d: clean recovery incorrectly reported reordering", cycle)
		}
	}

	runCleanRecovery(0)
	if got := d.State().ReoWndIncr; got != 4 {
		t.Fatalf("after one clean recovery reo_wnd_incr = %d, want 4", got)
	}
	runCleanRecovery(1)
	if got := d.State().ReoWndIncr; got != 3 {
		t.Fatalf("after two clean recoveries reo_wnd_incr = %d, want 3", got)
	}
	if got, want := d.ReoWnd(), 75*time.Millisecond; got != want {
		t.Fatalf("reduced reo_wnd = %v, want %v", got, want)
	}
}

func TestReorderingWindowZeroDuringHeavyRecovery(t *testing.T) {
	d := New(DefaultConfig())
	d.SetRTT(100*time.Millisecond, 100*time.Millisecond)
	d.OnDSACK(SACKBlock{Start: 0, End: 100}, at(10))
	d.OnDSACK(SACKBlock{Start: 0, End: 100}, at(20))
	if got := d.ReoWnd(); got != 50*time.Millisecond {
		t.Fatalf("reo_wnd = %v, want 50ms before recovery", got)
	}

	a := d.Send(100, 200, at(1_000))
	d.Send(200, 300, at(1_100))
	res := d.OnSACK([]SACKBlock{{Start: 200, End: 300}}, at(1_110))
	if !containsSegment(res.Lost, a) {
		t.Fatalf("A was not declared lost")
	}

	d.Retransmit(a, at(1_120))
	d.Retransmit(a, at(1_130))
	d.Retransmit(a, at(1_140))
	if got := d.ReoWnd(); got != 0 {
		t.Fatalf("reo_wnd = %v, want 0 once DupThresh retransmissions occurred in recovery", got)
	}
	if got := d.State().ReoWndIncr; got != 2 {
		t.Fatalf("forced-zero window must not erase reo_wnd_incr: got %d, want 2", got)
	}
}

func TestTLPSingleTailProbeAndRepair(t *testing.T) {
	d := newDetectorWithRTT(t, 100*time.Millisecond)
	tail := d.Send(1_000, 1_100, at(0))

	pto, ok := d.PTO()
	if !ok {
		t.Fatalf("PTO reported no outstanding packet")
	}
	if want := 400 * time.Millisecond; pto != want {
		t.Fatalf("single-in-flight PTO = %v, want 2*SRTT + WCDelAckT = %v", pto, want)
	}
	deadline, ok := d.PTODeadline()
	if !ok || !deadline.Equal(at(400)) {
		t.Fatalf("PTO deadline = %v (ok=%v), want %v", deadline, ok, at(400))
	}

	if _, ok := d.OnTLPTimer(at(399)); ok {
		t.Fatalf("TLP fired before its PTO deadline")
	}
	probe, ok := d.OnTLPTimer(at(400))
	if !ok {
		t.Fatalf("TLP did not fire at PTO deadline")
	}
	if probe.Segment != tail || probe.HighSeq != 1_100 {
		t.Fatalf("unexpected probe: %+v", probe)
	}
	if !tail.Retransmitted || tail.XmitCount != 2 {
		t.Fatalf("probe did not retransmit the tail: %+v", tail)
	}
	if !d.TLPActive() || d.TLPOutcome() != TLPPending {
		t.Fatalf("probe state not pending: active=%v outcome=%v", d.TLPActive(), d.TLPOutcome())
	}

	res := d.OnACKOnly(1_100, at(500))
	if res.TLP != TLPRepaired {
		t.Fatalf("ACK covering tlp_high_seq produced TLP outcome %v, want repaired", res.TLP)
	}
	if d.TLPActive() {
		t.Fatalf("TLP remained active after successful repair")
	}
	if d.TLPOutcome() != TLPRepaired {
		t.Fatalf("stored TLP outcome = %v, want repaired", d.TLPOutcome())
	}
}

func TestTLPProbeSpuriousViaDSACK(t *testing.T) {
	d := newDetectorWithRTT(t, 100*time.Millisecond)
	tail := d.Send(1_000, 1_100, at(0))

	probe, ok := d.TailLossProbe(at(400))
	if !ok {
		t.Fatalf("forced TLP probe failed")
	}
	if probe.HighSeq != tail.EndSeq {
		t.Fatalf("tlp_high_seq = %d, want %d", probe.HighSeq, tail.EndSeq)
	}

	if res := d.OnACKOnly(1_100, at(500)); res.TLP != TLPRepaired {
		t.Fatalf("preliminary ACK outcome = %v, want repaired", res.TLP)
	}

	// The original tail had actually arrived; the late probe is a duplicate.
	res := d.OnDSACK(SACKBlock{Start: 1_000, End: 1_100}, at(510))
	if res.TLP != TLPSpurious {
		t.Fatalf("DSACK outcome = %v, want spurious", res.TLP)
	}
	if d.TLPOutcome() != TLPSpurious {
		t.Fatalf("stored TLP outcome = %v, want spurious", d.TLPOutcome())
	}
	if !tail.Spurious {
		t.Fatalf("DSACK did not mark the TLP retransmission spurious")
	}
	if got, want := d.ReoWnd(), 25*time.Millisecond; got != want {
		t.Fatalf("DSACK did not grow reo_wnd: got %v, want %v", got, want)
	}
}

func TestTLPDuplicateACKDoesNotFalselyKillProbe(t *testing.T) {
	d := newDetectorWithRTT(t, 100*time.Millisecond)
	first := d.Send(900, 1_000, at(0))
	d.OnACKOnly(1_000, at(100)) // establish cumulative ACK
	tail := d.Send(1_000, 1_100, at(200))

	if _, ok := d.TailLossProbe(at(600)); !ok {
		t.Fatalf("forced TLP probe failed")
	}

	// A duplicate ACK that does not cover tlp_high_seq must be recognized as
	// a TLP duplicate, not as evidence that the probe was lost.
	res := d.OnACKOnly(1_000, at(610))
	if res.TLP != TLPDuplicate {
		t.Fatalf("duplicate ACK outcome = %v, want duplicate", res.TLP)
	}
	if !d.TLPActive() {
		t.Fatalf("duplicate ACK incorrectly resolved the probe")
	}
	if tail.Lost {
		t.Fatalf("duplicate ACK caused the probe segment to be marked lost")
	}
	if got := d.TLPDuplicateACKs(); got != 1 {
		t.Fatalf("duplicate ACK count = %d, want 1", got)
	}
	_ = first

	if res := d.OnACKOnly(1_100, at(700)); res.TLP != TLPRepaired {
		t.Fatalf("later ACK outcome = %v, want repaired", res.TLP)
	}
}

func TestPTOWithoutWCDelAckTForMultiplePackets(t *testing.T) {
	d := newDetectorWithRTT(t, 100*time.Millisecond)
	d.Send(0, 100, at(0))
	d.Send(100, 200, at(10))

	pto, ok := d.PTO()
	if !ok {
		t.Fatalf("PTO reported no outstanding data")
	}
	if want := 200 * time.Millisecond; pto != want {
		t.Fatalf("multi-packet PTO = %v, want 2*SRTT = %v", pto, want)
	}
}

func TestPTOLifetimeAndRemaining(t *testing.T) {
	d := newDetectorWithRTT(t, 100*time.Millisecond)
	d.Send(0, 100, at(0))

	remaining, ok := d.PTORemaining(at(100))
	if !ok || remaining != 300*time.Millisecond {
		t.Fatalf("PTORemaining = %v (ok=%v), want 300ms", remaining, ok)
	}
	if d.TLPProbe() != nil {
		t.Fatalf("TLPProbe is non-nil before any probe")
	}

	d.OnACKOnly(100, at(100))
	if _, ok := d.PTO(); ok {
		t.Fatalf("PTO reported data in flight after all data was ACKed")
	}
	if _, ok := d.PTODeadline(); ok {
		t.Fatalf("PTO deadline exists with no outstanding data")
	}
	if _, ok := d.RTODeadline(time.Second); ok {
		t.Fatalf("RTO deadline exists with no outstanding data")
	}
}

func TestRTODeadlineDelayedByReorderingWindow(t *testing.T) {
	d := New(DefaultConfig())
	d.SetRTT(100*time.Millisecond, 100*time.Millisecond)
	d.OnDSACK(SACKBlock{Start: 0, End: 100}, at(10))
	d.OnDSACK(SACKBlock{Start: 0, End: 100}, at(20))

	a := d.Send(100, 200, at(0))
	d.Send(200, 300, at(10))
	res := d.OnSACK([]SACKBlock{{Start: 200, End: 300}}, at(110))
	if containsSegment(res.Lost, a) {
		t.Fatalf("A must be protected by the 50ms reordering window")
	}

	deadline, ok := d.RTODeadline(50 * time.Millisecond)
	if !ok {
		t.Fatalf("RTO deadline not available")
	}
	// Oldest transmission + RTO would be 50ms, but RACK.xmit_ts (10ms) plus
	// the 50ms reordering window delays arming until 60ms.
	if !deadline.Equal(at(60)) {
		t.Fatalf("delayed RTO deadline = %v, want %v", deadline, at(60))
	}
}

func TestWrappedSequenceRACKAndTLP(t *testing.T) {
	d := newDetectorWithRTT(t, 100*time.Millisecond)

	a := d.Send(0xFFFFFFF0, 0x00000010, at(0))
	b := d.Send(0x00000010, 0x00000020, at(10))
	res := d.OnSACK([]SACKBlock{{Start: 0x00000010, End: 0x00000020}}, at(20))
	if !containsSegment(res.Delivered, b) {
		t.Fatalf("wrapping SACK did not deliver B")
	}
	if !containsSegment(res.Lost, a) {
		t.Fatalf("wrapped segment A was not declared lost")
	}
	state := d.State()
	if state.EndSeq != 0x00000020 {
		t.Fatalf("RACK.end_seq = %#x, want 0x20", state.EndSeq)
	}

	res = d.OnACKOnly(0x00000010, at(130))
	if !containsSegment(res.Acked, a) {
		t.Fatalf("cumulative ACK across the wrap did not acknowledge A")
	}
	if len(d.Segments()) == 0 {
		t.Fatalf("scoreboard unexpectedly empty before B was cumulatively ACKed")
	}
	res = d.OnACKOnly(0x00000020, at(140))
	if !containsSegment(res.Acked, b) {
		t.Fatalf("cumulative ACK 0x20 did not acknowledge wrapping segment B")
	}
	if got := d.Outstanding(); got != 0 {
		t.Fatalf("outstanding segments = %d, want 0", got)
	}

	// The TLP high-water mark also has to work across the wrap.
	d2 := newDetectorWithRTT(t, 100*time.Millisecond)
	tail := d2.Send(0xFFFFFFF0, 0x00000010, at(0))
	probe, ok := d2.TailLossProbe(at(400))
	if !ok || probe.HighSeq != 0x00000010 {
		t.Fatalf("wrapped TLP probe = %+v (ok=%v)", probe, ok)
	}
	if res := d2.OnACKOnly(0x00000010, at(500)); res.TLP != TLPRepaired {
		t.Fatalf("wrapped TLP ACK outcome = %v, want repaired", res.TLP)
	}
	if !tail.Acked {
		t.Fatalf("wrapping TLP tail was not acknowledged")
	}
}

func TestPartialSACKSplitsSegment(t *testing.T) {
	d := newDetectorWithRTT(t, 100*time.Millisecond)
	seg := d.Send(100, 200, at(0))

	res := d.OnSACK([]SACKBlock{{Start: 100, End: 150}}, at(10))
	if len(res.Delivered) != 1 || res.Delivered[0].Seq != 100 || res.Delivered[0].EndSeq != 150 {
		t.Fatalf("partial SACK produced delivered fragments %+v", res.Delivered)
	}
	if seg.Seq != 150 || seg.EndSeq != 200 {
		t.Fatalf("remaining segment = [%d,%d), want [150,200)", seg.Seq, seg.EndSeq)
	}

	res = d.OnSACK([]SACKBlock{{Start: 150, End: 200}}, at(20))
	if len(res.Delivered) != 1 || res.Delivered[0].Seq != 150 {
		t.Fatalf("second partial SACK produced %+v", res.Delivered)
	}
	if !seg.Sacked {
		t.Fatalf("segment was not fully SACKed after both fragments")
	}
	res = d.OnACKOnly(200, at(110))
	if len(res.Acked) != 1 {
		t.Fatalf("cumulative ACK removed %d segments, want 1", len(res.Acked))
	}
}
