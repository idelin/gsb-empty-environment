package iscsi

import (
	"errors"
	"math/rand"
	"runtime"
	"sync"
	"testing"
)

func TestSerialArithmeticWrap(t *testing.T) {
	cases := []struct {
		a, b uint32
		less bool
	}{
		{0xFFFFFFFE, 0xFFFFFFFF, true},
		{0xFFFFFFFF, 0, true},
		{0, 1, true},
		{0xFFFFFFFE, 1, true}, // wraps across zero
		{1, 0xFFFFFFFE, false},
		{5, 5, false},
		{0x7FFFFFFF, 0xFFFFFFFE, true}, // max valid span: 2^31 - 1
	}
	for _, c := range cases {
		if got := SerialLess(c.a, c.b); got != c.less {
			t.Errorf("SerialLess(%#x, %#x) = %v, want %v", c.a, c.b, got, c.less)
		}
		if got := SerialGreater(c.a, c.b); got == c.less && c.a != c.b {
			t.Errorf("SerialGreater(%#x, %#x) inconsistent with SerialLess", c.a, c.b)
		}
	}
	if !SerialLessEqual(7, 7) || !SerialGreaterEqual(7, 7) {
		t.Error("equality variants broken")
	}
}

// TestWindowWrapReorder submits commands straddling the 32-bit wrap point
// 0xFFFFFFFE -> 1 out of order and expects strict in-order delivery.
func TestWindowWrapReorder(t *testing.T) {
	var delivered []uint32
	s := NewSession(func(c *Command) { delivered = append(delivered, c.CmdSN) }, 0xFFFFFFFE, 8)

	// Arrive out of order, as if spread over multiple TCP connections.
	for _, sn := range []uint32{0xFFFFFFFF, 1, 0} {
		if err := s.Submit(&Command{CmdSN: sn, ITT: sn}); err != nil {
			t.Fatalf("Submit(%#x): %v", sn, err)
		}
	}
	if len(delivered) != 0 {
		t.Fatalf("delivered before gap filled: %x", delivered)
	}
	if err := s.Submit(&Command{CmdSN: 0xFFFFFFFE, ITT: 0xFFFFFFFE}); err != nil {
		t.Fatalf("Submit gap: %v", err)
	}

	want := []uint32{0xFFFFFFFE, 0xFFFFFFFF, 0, 1}
	if len(delivered) != len(want) {
		t.Fatalf("delivered %x, want %x", delivered, want)
	}
	for i := range want {
		if delivered[i] != want[i] {
			t.Fatalf("delivered[%d] = %#x, want %#x (full: %x)", i, delivered[i], want[i], delivered)
		}
	}
	if got := s.ExpCmdSN(); got != 2 {
		t.Fatalf("ExpCmdSN = %#x, want 2", got)
	}
	base := uint32(0xFFFFFFFE)
	if got, want := s.MaxCmdSN(), base+8-1+4; got != want {
		t.Fatalf("MaxCmdSN did not slide with consumption: got %#x, want %#x", got, want)
	}
}

// TestWindowDiscardsInvalid ensures out-of-window and duplicate PDUs are
// silently discarded without polluting the window or the reorder queue.
func TestWindowDiscardsInvalid(t *testing.T) {
	var delivered int
	s := NewSession(func(*Command) { delivered++ }, 100, 4) // window [100,103]

	if err := s.Submit(&Command{CmdSN: 104}); !errors.Is(err, ErrCmdSNOutsideWindow) {
		t.Fatalf("beyond MaxCmdSN: got %v", err)
	}
	if err := s.Submit(&Command{CmdSN: 99}); !errors.Is(err, ErrDuplicateCmdSN) {
		t.Fatalf("expired CmdSN: got %v", err)
	}
	if s.PendingOOO() != 0 {
		t.Fatalf("invalid PDUs polluted reorder queue: %d pending", s.PendingOOO())
	}

	// Queue 101, then duplicate it; queue must hold exactly one copy.
	if err := s.Submit(&Command{CmdSN: 101}); err != nil {
		t.Fatal(err)
	}
	if err := s.Submit(&Command{CmdSN: 101}); !errors.Is(err, ErrDuplicateCmdSN) {
		t.Fatalf("duplicate queued CmdSN: got %v", err)
	}
	if s.PendingOOO() != 1 {
		t.Fatalf("duplicate polluted reorder queue: %d pending", s.PendingOOO())
	}

	// Fill the gap; only 100 and 101 may be delivered.
	if err := s.Submit(&Command{CmdSN: 100}); err != nil {
		t.Fatal(err)
	}
	if delivered != 2 {
		t.Fatalf("delivered %d commands, want 2", delivered)
	}
	if got := s.ExpCmdSN(); got != 102 {
		t.Fatalf("ExpCmdSN = %d, want 102", got)
	}
}

// TestImmediateBypass verifies I=1 commands cross an out-of-order gap, are
// delivered immediately, and never advance or stall the CmdSN window.
func TestImmediateBypass(t *testing.T) {
	var delivered []uint32
	var imm []uint32
	s := NewSession(func(c *Command) {
		if c.Immediate {
			imm = append(imm, c.CmdSN)
			return
		}
		delivered = append(delivered, c.CmdSN)
	}, 100, 4)

	// Gap at 100: 102 is queued and cannot be delivered yet.
	if err := s.Submit(&Command{CmdSN: 102, ITT: 2}); err != nil {
		t.Fatal(err)
	}
	// Immediate task-management command arrives with a current CmdSN but
	// must bypass the gap and not consume a sequence slot.
	if err := s.Submit(&Command{CmdSN: 100, ITT: 9, Immediate: true}); err != nil {
		t.Fatal(err)
	}
	if len(imm) != 1 || imm[0] != 100 {
		t.Fatalf("immediate command not delivered at once: %x", imm)
	}
	if got := s.ExpCmdSN(); got != 100 {
		t.Fatalf("immediate command advanced ExpCmdSN to %d", got)
	}
	if len(delivered) != 0 {
		t.Fatalf("gap wrongly drained by immediate command: %v", delivered)
	}

	// Fill the gap; the queued command flows and the window is not stuck.
	if err := s.Submit(&Command{CmdSN: 100, ITT: 1}); err != nil {
		t.Fatal(err)
	}
	if err := s.Submit(&Command{CmdSN: 101, ITT: 3}); err != nil {
		t.Fatal(err)
	}
	want := []uint32{100, 101, 102}
	if len(delivered) != len(want) {
		t.Fatalf("delivered %v, want %v", delivered, want)
	}
	for i := range want {
		if delivered[i] != want[i] {
			t.Fatalf("delivered = %v, want %v", delivered, want)
		}
	}
	if got := s.ExpCmdSN(); got != 103 {
		t.Fatalf("ExpCmdSN = %d, want 103", got)
	}
}

// TestStatSNAckAndSnack covers per-connection StatSN allocation, cumulative
// ExpStatSN acknowledgement, and SNACK-based retransmission of the
// unacknowledged remainder.
func TestStatSNAckAndSnack(t *testing.T) {
	s := NewSession(nil, 0, 8)
	if _, err := s.AddConnection(1); err != nil {
		t.Fatal(err)
	}
	if _, err := s.AddConnection(2); err != nil {
		t.Fatal(err)
	}

	// StatSN sequences are independent per connection.
	for i := uint32(0); i < 3; i++ {
		r, err := s.SendResponse(1, 0x100+i, nil)
		if err != nil {
			t.Fatal(err)
		}
		if r.StatSN != i {
			t.Fatalf("conn1 StatSN = %d, want %d", r.StatSN, i)
		}
	}
	r, err := s.SendResponse(2, 0x200, nil)
	if err != nil {
		t.Fatal(err)
	}
	if r.StatSN != 0 {
		t.Fatalf("conn2 StatSN = %d, want 0 (independent sequence)", r.StatSN)
	}

	// ExpStatSN=2 cumulatively acknowledges StatSN 0 and 1 on conn 1.
	if err := s.AckResponses(1, 2); err != nil {
		t.Fatal(err)
	}
	if n := s.UnackedResponses(1); n != 1 {
		t.Fatalf("unacked on conn1 = %d, want 1", n)
	}

	// SNACK for the full run returns only the still-unacked StatSN 2.
	got, err := s.SnackRetransmit(1, 0, 3)
	if err != nil {
		t.Fatal(err)
	}
	if len(got) != 1 || got[0].StatSN != 2 {
		t.Fatalf("SNACK retransmit = %+v, want only StatSN 2", got)
	}

	// Ack the rest; the buffer drains and SNACK finds nothing.
	if err := s.AckResponses(1, 3); err != nil {
		t.Fatal(err)
	}
	got, err = s.SnackRetransmit(1, 0, 3)
	if err != nil {
		t.Fatal(err)
	}
	if len(got) != 0 {
		t.Fatalf("SNACK after full ack returned %d responses", len(got))
	}

	// Responses on a failed connection are refused.
	if err := s.FailConnection(1); err != nil {
		t.Fatal(err)
	}
	if _, err := s.SendResponse(1, 0x300, nil); !errors.Is(err, ErrConnectionNotActive) {
		t.Fatalf("SendResponse on failed conn: got %v", err)
	}
}

// TestConcurrentSubmitRace hammers the session from many goroutines
// modelling multiple TCP connections, with shuffled commands straddling the
// 32-bit wrap point, plus Immediate traffic. The SCSI layer must observe
// every non-immediate command exactly once, in strict serial order.
func TestConcurrentSubmitRace(t *testing.T) {
	const n = 4000
	start := uint32(0xFFFFFF00) // crosses 0xFFFFFFFF -> 0 mid-stream

	var mu sync.Mutex
	var order []uint32
	immCount := 0
	s := NewSession(func(c *Command) {
		mu.Lock()
		if c.Immediate {
			immCount++
		} else {
			order = append(order, c.CmdSN)
		}
		mu.Unlock()
	}, start, 64)

	for cid := uint16(1); cid <= 4; cid++ {
		if _, err := s.AddConnection(cid); err != nil {
			t.Fatal(err)
		}
	}

	sns := make([]uint32, n)
	for i := range sns {
		sns[i] = start + uint32(i)
	}
	rand.New(rand.NewSource(42)).Shuffle(len(sns), func(i, j int) { sns[i], sns[j] = sns[j], sns[i] })

	var wg sync.WaitGroup
	chunk := n / 8
	for g := 0; g < 8; g++ {
		wg.Add(1)
		go func(g int) {
			defer wg.Done()
			cid := uint16(g%4) + 1
			// Local backlog: commands that arrive ahead of the window are
			// re-queued at the back, exactly like a transport retransmitting
			// after a CmdSN-outside-window rejection. Never block on a
			// single command, or the window could never slide.
			var backlog []*Command
			for i := g * chunk; i < (g+1)*chunk; i++ {
				backlog = append(backlog, &Command{CmdSN: sns[i], ITT: uint32(i) + 1, CID: cid})
			}
			for len(backlog) > 0 {
				cmd := backlog[0]
				backlog = backlog[1:]
				err := s.Submit(cmd)
				switch {
				case errors.Is(err, ErrCmdSNOutsideWindow):
					backlog = append(backlog, cmd)
					runtime.Gosched()
				case err != nil:
					t.Errorf("Submit(%#x): %v", cmd.CmdSN, err)
				}
				if cmd.ITT%97 == 0 {
					// Immediate traffic must never disturb the window.
					if err := s.Submit(&Command{CmdSN: cmd.CmdSN, ITT: 0xFFFF0000 + cmd.ITT, CID: cid, Immediate: true}); err != nil {
						t.Errorf("immediate Submit: %v", err)
					}
				}
			}
		}(g)
	}
	wg.Wait()

	mu.Lock()
	defer mu.Unlock()
	if len(order) != n {
		t.Fatalf("delivered %d commands, want %d", len(order), n)
	}
	for i, sn := range order {
		if want := start + uint32(i); sn != want {
			t.Fatalf("order[%d] = %#x, want %#x", i, sn, want)
		}
	}
	if immCount == 0 {
		t.Fatal("no immediate commands were delivered")
	}
	if got := s.ExpCmdSN(); got != start+n {
		t.Fatalf("ExpCmdSN = %#x, want %#x", got, start+n)
	}
	if s.PendingOOO() != 0 {
		t.Fatalf("reorder queue leaked %d commands", s.PendingOOO())
	}
}
