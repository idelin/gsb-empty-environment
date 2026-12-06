package tftpsec

import (
	"errors"
	"io"
	"time"
)

type direction int

const (
	dirRead  direction = iota // server sends DATA (RRQ)
	dirWrite                  // server receives DATA (WRQ)
)

type sessionState int

const (
	stReadOptAck  sessionState = iota // read: OACK sent, waiting ACK block 0
	stReadWaitACK                     // read: DATA window in flight, waiting ACK
	stWriteOptAck                     // write: OACK sent, waiting ACK block 0
	stWriteData                       // write: ACK0 sent, waiting DATA
	stTerminal                        // completed or failed; retained for grace pruning
)

// Session is one TID-bound transfer state machine. All fields are guarded by
// Engine.mu; Session methods are called with the engine lock held.
type Session struct {
	peer Peer
	key  string
	dir  direction

	state sessionState
	done  bool

	policy    Policy
	blockSize int
	window    int
	timeout   time.Duration

	createdAt    time.Time
	lastActivity time.Time
	deadline     time.Time
	retries      int

	// Read side: absolute 1-based data sequence. Wire block = uint16(seq),
	// so seq 65536 encodes wire block 0 under WrapAllow.
	rf       ReadFile
	size     int64
	totalSeq uint64
	sentSeq  uint64 // highest absolute seq whose DATA has been emitted
	ackSeq   uint64 // highest cumulatively acknowledged absolute seq

	// Write side.
	wf           WriteFile
	writeSeq     uint64 // next expected absolute DATA seq (starts at 1)
	written      int64
	declaredSize int64 // tsize from WRQ, 0 if absent
	lastAckBlock uint16

	filesClosed bool

	// Diagnostics.
	dupACKCount   int64
	dupDATACount  int64
	outOfOrderCnt int64
}

// Peer returns the bound client endpoint.
func (s *Session) Peer() Peer { return s.peer }

// State returns the current state name (useful in tests/observability).
func (s *Session) State() string {
	switch s.state {
	case stReadOptAck:
		return "read-option-ack"
	case stReadWaitACK:
		return "read-wait-ack"
	case stWriteOptAck:
		return "write-option-ack"
	case stWriteData:
		return "write-data"
	case stTerminal:
		return "terminal"
	default:
		return "unknown"
	}
}

func (s *Session) closeFiles() error {
	if s.filesClosed {
		return nil
	}
	s.filesClosed = true
	var firstErr error
	if s.rf != nil {
		if err := s.rf.Close(); err != nil {
			firstErr = err
		}
	}
	if s.wf != nil {
		if err := s.wf.Close(); err != nil && firstErr == nil {
			firstErr = err
		}
	}
	return firstErr
}

// terminate closes storage, marks the session terminal and returns one ERROR
// datagram. The session stays in the map until idle pruning so late packets
// are still answered deterministically (or suppressed).
func (s *Session) terminate(e *Engine, code uint16, msg string) [][]byte {
	_ = s.closeFiles()
	s.state = stTerminal
	s.done = true
	s.lastActivity = e.now()
	return e.errorDatagrams(code, msg)
}

func (s *Session) completeRead(e *Engine) [][]byte {
	_ = s.closeFiles()
	s.state = stTerminal
	s.done = true
	s.lastActivity = e.now()
	e.metrics.TransfersCompleted++
	return nil
}

func (s *Session) completeWrite(e *Engine) [][]byte {
	_ = s.closeFiles()
	s.state = stTerminal
	s.done = true
	s.lastActivity = e.now()
	e.metrics.TransfersCompleted++
	return [][]byte{e.encodePacket(&Packet{Opcode: OpACK, Block: s.lastAckBlock})}
}

// initRead computes the absolute sequence count including the RFC 1350
// zero-length terminator when the file size is an exact block multiple.
func (s *Session) initRead(size int64) {
	s.size = size
	bs := int64(s.blockSize)
	switch {
	case size <= 0:
		s.totalSeq = 1 // empty file: one zero-length DATA block
	case size%bs == 0:
		s.totalSeq = uint64(size/bs) + 1 // full blocks plus zero-length terminator
	default:
		s.totalSeq = uint64((size + bs - 1) / bs)
	}
}

// readBlock reads absolute sequence seq from the file at the block offset and
// returns the wire block number and payload (may be empty for terminators).
func (s *Session) readBlock(seq uint64) (uint16, []byte, error) {
	offset := int64(seq-1) * int64(s.blockSize)
	buf := make([]byte, s.blockSize)
	n, err := s.rf.ReadAt(buf, offset)
	if err != nil && !errors.Is(err, io.EOF) {
		return 0, nil, err
	}
	return uint16(seq), buf[:n], nil
}

// mapWireToSeq maps a 16-bit wire block number to the absolute sequence
// nearest to ref, correctly resolving the 65535 -> 0 wrap cycle. Wire block
// 0 in the first cycle denotes absolute sequence 65536.
func mapWireToSeq(wire uint16, ref uint64) uint64 {
	cycle := ref / 65536
	best := uint64(0)
	bestDist := uint64(^uint64(0))
	for c := int64(cycle) - 1; c <= int64(cycle)+1; c++ {
		if c < 0 {
			continue
		}
		seq := uint64(c)*65536 + uint64(wire)
		if seq == 0 {
			seq = 65536
		}
		d := seq - ref
		if seq < ref {
			d = ref - seq
		}
		if d < bestDist {
			bestDist = d
			best = seq
		}
	}
	return best
}

// pumpRead emits the next window of DATA blocks that fit the negotiated
// window and the policy burst cap. Every emitted DATA is checked against the
// per-packet amplification ratio of the triggering datagram.
func (s *Session) pumpRead(e *Engine, now time.Time, triggerLen int) [][]byte {
	var out [][]byte
	guard := AmplificationGuard{MaxRatio: e.policy.MaxAmplifyRatio}
	for s.sentSeq < s.totalSeq && s.sentSeq-s.ackSeq < uint64(s.window) {
		seq := s.sentSeq + 1
		if e.policy.Wrap == WrapDeny && seq > 0xffff {
			e.metrics.WrapRejections++
			return s.terminate(e, ErrCodeIllegalOperation, "block number 65535->0 wrap is denied by server policy")
		}
		block, data, err := s.readBlock(seq)
		if err != nil {
			return s.terminate(e, ErrCodeIllegalOperation, "failed to read transfer block")
		}
		dg := e.encodePacket(&Packet{Opcode: OpDATA, Block: block, Data: data})
		if dg == nil {
			return s.terminate(e, ErrCodeIllegalOperation, "failed to encode DATA block")
		}
		if err := guard.Check(triggerLen, len(dg)); err != nil {
			e.metrics.AmplificationBlocks++
			return s.terminate(e, ErrCodeIllegalOperation, "response amplification exceeds policy limit")
		}
		out = append(out, dg)
		s.sentSeq = seq
		e.metrics.BytesSent += int64(len(dg))
	}
	s.state = stReadWaitACK
	s.deadline = now.Add(s.timeout)
	s.lastActivity = now
	return out
}

// dispatch routes a packet belonging to this bound session.
func (s *Session) dispatch(e *Engine, pkt *Packet, now time.Time, rawLen int) [][]byte {
	switch pkt.Opcode {
	case OpACK:
		return s.handleACK(e, pkt, now, rawLen)
	case OpDATA:
		return s.handleDATA(e, pkt, now)
	case OpERROR:
		// The peer aborted the transfer; release resources silently.
		_ = s.closeFiles()
		s.state = stTerminal
		s.done = true
		s.lastActivity = now
		return nil
	case OpOACK:
		// Clients never send OACK to a server.
		return s.terminate(e, ErrCodeIllegalOperation, "unexpected OACK from client")
	default:
		return s.terminate(e, ErrCodeIllegalOperation, "unexpected opcode in session")
	}
}

func (s *Session) handleACK(e *Engine, pkt *Packet, now time.Time, rawLen int) [][]byte {
	s.lastActivity = now

	switch s.state {
	case stReadOptAck:
		if pkt.Block != 0 {
			return s.terminate(e, ErrCodeIllegalOperation, "expected ACK block 0 to confirm OACK")
		}
		s.state = stReadWaitACK
		return s.pumpRead(e, now, rawLen)

	case stWriteOptAck:
		if pkt.Block != 0 {
			return s.terminate(e, ErrCodeIllegalOperation, "expected ACK block 0 to confirm OACK")
		}
		s.state = stWriteData
		return nil

	case stReadWaitACK:
		return s.handleReadACK(e, pkt, now, rawLen)

	case stWriteData:
		// The write peer is the DATA sender; stray ACKs do not advance state.
		return nil

	case stTerminal:
		// Late/duplicate ACK after completion: suppress any retransmission.
		e.metrics.DuplicateACKs++
		s.dupACKCount++
		return nil
	}
	return nil
}

// handleReadACK applies cumulative block acknowledgement with strict
// duplicate suppression: an ACK at or below ackSeq triggers no new DATA and
// no retransmission, which prevents duplicate-ACK amplification floods.
func (s *Session) handleReadACK(e *Engine, pkt *Packet, now time.Time, rawLen int) [][]byte {
	k := mapWireToSeq(pkt.Block, s.ackSeq+1)
	if k <= s.ackSeq {
		e.metrics.DuplicateACKs++
		s.dupACKCount++
		return nil
	}
	if k > s.sentSeq {
		return s.terminate(e, ErrCodeIllegalOperation, "ACK for block that was never sent")
	}
	s.ackSeq = k
	s.retries = 0
	if s.ackSeq >= s.totalSeq {
		return s.completeRead(e)
	}
	return s.pumpRead(e, now, rawLen)
}

func (s *Session) handleDATA(e *Engine, pkt *Packet, now time.Time) [][]byte {
	s.lastActivity = now

	switch s.state {
	case stWriteOptAck:
		return s.terminate(e, ErrCodeIllegalOperation, "DATA received before OACK was acknowledged")
	case stReadOptAck, stReadWaitACK:
		// A read session expects ACKs, not DATA.
		return s.terminate(e, ErrCodeIllegalOperation, "DATA received on a read transfer")
	case stTerminal:
		// Duplicate final DATA after completion: re-send the final ACK
		// (small, idempotent) without touching the file again.
		if s.dir == dirWrite {
			e.metrics.DuplicateDATA++
			s.dupDATACount++
			return [][]byte{e.encodePacket(&Packet{Opcode: OpACK, Block: s.lastAckBlock})}
		}
		return nil
	}

	// stWriteData
	b := pkt.Block
	if e.policy.Wrap == WrapDeny && s.writeSeq == 65536 && b == 0 {
		e.metrics.WrapRejections++
		return s.terminate(e, ErrCodeIllegalOperation, "block number 65535->0 wrap is denied by server policy")
	}

	expectedWire := uint16(s.writeSeq)
	switch {
	case b == expectedWire:
		if len(pkt.Data) > s.blockSize {
			return s.terminate(e, ErrCodeIllegalOperation, "DATA payload exceeds negotiated block size")
		}
		newWritten := s.written + int64(len(pkt.Data))
		if newWritten > e.policy.MaxWriteBytes || (s.declaredSize > 0 && newWritten > s.declaredSize) {
			e.metrics.QuotaRejections++
			return s.terminate(e, ErrCodeDiskFull, "write exceeds declared or policy size quota")
		}
		if _, err := s.wf.Write(pkt.Data); err != nil {
			return s.terminate(e, ErrCodeDiskFull, "failed to write transfer data")
		}
		s.written = newWritten
		ackedSeq := s.writeSeq
		s.writeSeq++
		s.lastAckBlock = uint16(ackedSeq)
		e.metrics.BytesReceived += int64(len(pkt.Data))
		ack := e.encodePacket(&Packet{Opcode: OpACK, Block: s.lastAckBlock})
		if len(pkt.Data) < s.blockSize {
			return s.completeWrite(e)
		}
		return [][]byte{ack}

	case b == uint16(s.writeSeq-1):
		// Retransmitted previous block after a lost ACK: acknowledge again
		// without appending duplicate bytes.
		e.metrics.DuplicateDATA++
		s.dupDATACount++
		return [][]byte{e.encodePacket(&Packet{Opcode: OpACK, Block: uint16(s.writeSeq - 1)})}

	default:
		// Gap/reordering or future block: return cumulative ACK of the last
		// contiguous block to drive retransmission, without writing anything.
		e.metrics.OutOfOrderBlocks++
		s.outOfOrderCnt++
		return [][]byte{e.encodePacket(&Packet{Opcode: OpACK, Block: uint16(s.writeSeq - 1)})}
	}
}
