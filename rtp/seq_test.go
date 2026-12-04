package rtp

import "testing"

// establishValid drives NewSeqState through its two-packet probation so the
// tracker is valid with BaseSeq == first+1.
func establishValid(t *testing.T, first uint16) *SeqState {
	t.Helper()
	s := NewSeqState(first)
	if s.Valid() {
		t.Fatalf("NewSeqState(%d) should arm probation", first)
	}
	if s.Update(first) {
		t.Fatalf("probation packet %d must not be counted", first)
	}
	if s.Update(first + 1) {
		t.Fatalf("probation completion packet %d must not be counted", first+1)
	}
	if !s.Valid() {
		t.Fatalf("source did not become valid after two sequential packets")
	}
	if s.BaseSeq != first+1 || s.MaxSeq != first+1 {
		t.Fatalf("post-probation base/max = %d/%d, want %d", s.BaseSeq, s.MaxSeq, first+1)
	}
	return s
}

func TestProbationResetsOnGap(t *testing.T) {
	s := NewSeqState(100) // armed max=99 probation=2
	s.Update(100)         // probation 2->1, max=100
	if s.Probation != 1 {
		t.Fatalf("probation = %d, want 1", s.Probation)
	}
	s.Update(500) // out of sequence -> re-arm
	if s.Probation != MinSequential {
		t.Fatalf("probation after gap = %d, want %d", s.Probation, MinSequential)
	}
	if s.MaxSeq != 100 {
		t.Fatalf("MaxSeq changed to %d on probation gap", s.MaxSeq)
	}
	s.Update(101) // matching max+1
	s.Update(102) // completes
	if !s.Valid() {
		t.Fatal("expected valid after re-established sequential run")
	}
	if s.BaseSeq != 102 {
		t.Fatalf("BaseSeq = %d, want 102", s.BaseSeq)
	}
}

func TestWrap65535To0InOrder(t *testing.T) {
	s := establishValid(t, 65530) // validated base = 65531
	seqs := []uint16{65532, 65533, 65534, 65535, 0, 1}
	for _, seq := range seqs {
		if !s.Update(seq) {
			t.Fatalf("in-order/wrap seq %d rejected", seq)
		}
	}
	if s.Cycles != RTPSeqMod {
		t.Fatalf("Cycles = %d, want %d", s.Cycles, RTPSeqMod)
	}
	if s.MaxSeq != 1 {
		t.Fatalf("MaxSeq = %d, want 1", s.MaxSeq)
	}
	if got := s.ExtendedMaxSeq(); got != 65537 {
		t.Fatalf("ExtendedMaxSeq = %d, want 65537", got)
	}
	if got := s.Expected(); got != 6 {
		t.Fatalf("Expected = %d, want 6", got)
	}
	if s.Received != 6 {
		t.Fatalf("Received = %d, want 6", s.Received)
	}
	if s.CumulativeLost() != 0 {
		t.Fatalf("CumulativeLost = %d, want 0", s.CumulativeLost())
	}
}

func TestOutOfOrderWrapWithLossAndLateFill(t *testing.T) {
	s := establishValid(t, 65530) // base 65531
	// 65534 is lost initially; 0 crosses the wrap out of order relative to it.
	for _, seq := range []uint16{65532, 65533, 65535, 0} {
		if !s.Update(seq) {
			t.Fatalf("seq %d rejected", seq)
		}
	}
	if s.Cycles != RTPSeqMod {
		t.Fatalf("Cycles = %d, want one wrap", s.Cycles)
	}
	snap := s.SnapshotLoss()
	if snap.ExpectedInterval != 5 {
		t.Fatalf("ExpectedInterval = %d, want 5", snap.ExpectedInterval)
	}
	if snap.ReceivedInterval != 4 {
		t.Fatalf("ReceivedInterval = %d, want 4", snap.ReceivedInterval)
	}
	if snap.LostInterval != 1 {
		t.Fatalf("LostInterval = %d, want 1", snap.LostInterval)
	}
	wantFraction := uint8(256 * 1 / 5) // 51
	if snap.FractionLost != wantFraction {
		t.Fatalf("FractionLost = %d, want %d", snap.FractionLost, wantFraction)
	}
	if snap.CumulativeLost != 1 {
		t.Fatalf("CumulativeLost = %d, want 1", snap.CumulativeLost)
	}
	if wire := EncodeSigned24(snap.CumulativeLost); wire != [3]byte{0x00, 0x00, 0x01} {
		t.Fatalf("cumulative wire = %02x%02x%02x", wire[0], wire[1], wire[2])
	}

	// Late retransmission of 65534 arrives within MAX_MISORDER window and is
	// counted as a reordered packet; MaxSeq must not move backwards.
	if !s.Update(65534) {
		t.Fatal("late reordered 65534 should be accepted")
	}
	if s.MaxSeq != 0 {
		t.Fatalf("MaxSeq moved to %d on reorder", s.MaxSeq)
	}
	if s.Received != 5 || s.CumulativeLost() != 0 {
		t.Fatalf("after late fill: received=%d lost=%d", s.Received, s.CumulativeLost())
	}

	// Second interval has zero expected growth (max unchanged) but one more
	// received packet: fraction must be zero and cumulative back to zero.
	snap2 := s.SnapshotLoss()
	if snap2.FractionLost != 0 {
		t.Fatalf("second interval fraction = %d, want 0", snap2.FractionLost)
	}
	if snap2.CumulativeLost != 0 {
		t.Fatalf("second snapshot cumulative = %d, want 0", snap2.CumulativeLost)
	}
}

func TestDuplicatesDriveNegativeCumulativeLoss(t *testing.T) {
	s := establishValid(t, 1000) // base 1001
	for seq := uint16(1002); seq <= 1010; seq++ {
		if !s.Update(seq) {
			t.Fatalf("seq %d rejected", seq)
		}
	}
	if s.Expected() != 9 || s.Received != 9 {
		t.Fatalf("baseline expected=%d received=%d", s.Expected(), s.Received)
	}
	// Duplicate the highest sequence twice: udelta=0 takes the in-order path
	// and each duplicate is counted as received.
	s.Update(1010)
	s.Update(1010)
	if s.Received != 11 {
		t.Fatalf("Received = %d, want 11", s.Received)
	}
	lost := s.CumulativeLost()
	if lost != -2 {
		t.Fatalf("CumulativeLost = %d, want -2", lost)
	}
	wire := EncodeSigned24(lost)
	if wire != [3]byte{0xFF, 0xFF, 0xFE} {
		t.Fatalf("negative loss wire = %02x%02x%02x, want fffffe", wire[0], wire[1], wire[2])
	}
	if back := DecodeSigned24(wire[:]); back != -2 {
		t.Fatalf("decode round trip = %d, want -2", back)
	}
	snap := s.SnapshotLoss()
	if snap.CumulativeLost != -2 {
		t.Fatalf("snapshot cumulative = %d, want -2", snap.CumulativeLost)
	}
	if snap.FractionLost != 0 {
		t.Fatalf("fraction with duplicate interval = %d, want 0", snap.FractionLost)
	}
}

func TestMaxDropoutLargeJumpSetsBadSeq(t *testing.T) {
	s := establishValid(t, 1000) // base/max 1001
	// Jump of exactly MAX_DROPOUT (3000): udelta=3000 is not < 3000, so it
	// enters the large-jump branch.
	if s.Update(4001) {
		t.Fatal("large jump packet must not be counted immediately")
	}
	if s.BadSeq != 4002 {
		t.Fatalf("BadSeq = %d, want 4002", s.BadSeq)
	}
	if s.MaxSeq != 1001 {
		t.Fatalf("MaxSeq = %d, want 1001 (jump not accepted)", s.MaxSeq)
	}
	// The next sequential packet at BadSeq confirms a restart.
	if s.Update(4002) {
		t.Fatal("confirming bad packet triggers re-sync and is not counted")
	}
	if s.Probation != MinSequential {
		t.Fatalf("Probation after restart = %d, want %d", s.Probation, MinSequential)
	}
	if s.BaseSeq != 4002 || s.MaxSeq != 4002 {
		t.Fatalf("restart state base/max = %d/%d, want 4002/4002", s.BaseSeq, s.MaxSeq)
	}
	if s.Cycles != 0 || s.BadSeq != RTPSeqMod+1 {
		t.Fatalf("restart did not reset cycles/bad_seq: cycles=%d bad=%d", s.Cycles, s.BadSeq)
	}
	// Recover through probation.
	s.Update(4003)
	s.Update(4004)
	if !s.Valid() {
		t.Fatal("tracker did not re-validate after restart")
	}
	if !s.Update(4005) {
		t.Fatal("post-restart in-order packet should be counted")
	}
	if s.Received != 1 || s.Expected() != 1 {
		t.Fatalf("post-restart counts received=%d expected=%d", s.Received, s.Expected())
	}
}

func TestMaxMisorderWindowToleratesReorder(t *testing.T) {
	s := establishValid(t, 1000) // base 1001
	for seq := uint16(1002); seq <= 1010; seq++ {
		s.Update(seq)
	}
	before := s.Received
	// 5 packets behind max: modular udelta = 65531, inside the
	// duplicate/reorder tail window.
	if !s.Update(1005) {
		t.Fatal("small reorder should be accepted")
	}
	if s.MaxSeq != 1010 {
		t.Fatalf("MaxSeq = %d, must not advance on reorder", s.MaxSeq)
	}
	if s.Received != before+1 {
		t.Fatalf("reorder not counted: received %d -> %d", before, s.Received)
	}

	// 150 packets behind: beyond MAX_MISORDER -> large-jump/bad path.
	if s.Update(860) {
		t.Fatal("far-behind packet should enter bad-seq path")
	}
	if s.BadSeq != 861 {
		t.Fatalf("BadSeq = %d, want 861", s.BadSeq)
	}
}

func TestReportBlockEncodesStats(t *testing.T) {
	s := establishValid(t, 2000) // base 2001
	// Expect 2002..2021 (20 packets); lose 5 in the middle (2010..2014).
	for seq := uint16(2002); seq <= 2021; seq++ {
		if seq >= 2010 && seq <= 2014 {
			continue
		}
		s.Process(seq, uint32(seq)*3000, uint32(seq)*3000) // constant transit -> J=0
	}
	rb := s.ReportBlock(0x11223344, 0x01020304, 0x00000500)
	if rb.SSRC != 0x11223344 {
		t.Fatalf("SSRC = %x", rb.SSRC)
	}
	if rb.HighestSequence != 2021 {
		t.Fatalf("HighestSequence = %d, want 2021", rb.HighestSequence)
	}
	if rb.CumulativeLost != 5 {
		t.Fatalf("CumulativeLost = %d, want 5", rb.CumulativeLost)
	}
	// fraction = floor(256*5/20) = 64
	if rb.FractionLost != 64 {
		t.Fatalf("FractionLost = %d, want 64", rb.FractionLost)
	}
	if rb.Jitter != 0 {
		t.Fatalf("Jitter = %d, want 0 for constant transit", rb.Jitter)
	}
	if rb.LastSR != 0x01020304 || rb.DelaySinceLastSR != 0x00000500 {
		t.Fatalf("LSR/DLSR = %x/%x", rb.LastSR, rb.DelaySinceLastSR)
	}
}
