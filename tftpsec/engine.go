package tftpsec

import (
	"errors"
	"net"
	"os"
	"strconv"
	"strings"
	"sync"
	"time"
)

// Peer identifies a TFTP client transport endpoint: IP address plus source UDP
// port. A session is strictly bound to exactly one Peer; this is the TID
// binding that defeats cross-port session hijacking.
type Peer struct {
	IP   net.IP
	Port int
}

// key returns the stable map key for the peer (IP canonical string + port).
func (p Peer) key() string {
	if p.IP == nil {
		return ":" + strconv.Itoa(p.Port)
	}
	return p.IP.String() + ":" + strconv.Itoa(p.Port)
}

// String renders the peer as host:port.
func (p Peer) String() string {
	return net.JoinHostPort(p.IP.String(), strconv.Itoa(p.Port))
}

// UDPAddr returns a UDP address suitable for WriteTo.
func (p Peer) UDPAddr() *net.UDPAddr {
	return &net.UDPAddr{IP: append(net.IP(nil), p.IP...), Port: p.Port}
}

// PeerFromAddr builds a Peer from a net.Addr such as *net.UDPAddr.
func PeerFromAddr(a net.Addr) Peer {
	if ua, ok := a.(*net.UDPAddr); ok {
		return Peer{IP: append(net.IP(nil), ua.IP...), Port: ua.Port}
	}
	host, portText, err := net.SplitHostPort(a.String())
	if err != nil {
		return Peer{}
	}
	port, _ := strconv.Atoi(portText)
	return Peer{IP: net.ParseIP(host), Port: port}
}

// Metrics is a concurrency-safe snapshot of engine counters.
type Metrics struct {
	Requests            int64
	MalformedPackets    int64
	PathRejections      int64
	OptionRejections    int64
	AmplificationBlocks int64
	QuotaRejections     int64
	UnknownTID          int64
	DuplicateACKs       int64
	DuplicateDATA       int64
	OutOfOrderBlocks    int64
	WrapRejections      int64
	SessionsCreated     int64
	TransfersCompleted  int64
	Retransmissions     int64
	BytesSent           int64
	BytesReceived       int64
}

// Config configures an Engine.
type Config struct {
	// Policy is the security policy. The zero value selects DefaultPolicy.
	Policy Policy
	// FS is the storage backend (required).
	FS FileSystem
	// Now defaults to time.Now; inject a clock in tests.
	Now func() time.Time
}

// Engine is the security-aware, transport-agnostic TFTP state machine.
//
// Call Handle for each received datagram; it returns encoded reply datagrams
// that the caller sends back to the originating Peer. The engine keeps one
// Session per bound client (IP, Port). All methods are safe for concurrent
// use, though a UDP loop typically calls Handle from a single goroutine.
type Engine struct {
	policy   Policy
	fs       FileSystem
	now      func() time.Time
	mu       sync.Mutex
	sessions map[string]*Session
	metrics  Metrics
	closed   bool
}

// NewEngine validates config and constructs an Engine.
func NewEngine(cfg Config) (*Engine, error) {
	pol := cfg.Policy
	if pol == (Policy{}) {
		pol = DefaultPolicy()
	}
	if err := pol.Validate(); err != nil {
		return nil, err
	}
	if cfg.FS == nil {
		return nil, errors.New("tftpsec: Config.FS is required")
	}
	now := cfg.Now
	if now == nil {
		now = time.Now
	}
	return &Engine{
		policy:   pol,
		fs:       cfg.FS,
		now:      now,
		sessions: make(map[string]*Session),
	}, nil
}

// Policy returns the active policy.
func (e *Engine) Policy() Policy { return e.policy }

// Metrics returns a snapshot of counters.
func (e *Engine) Metrics() Metrics {
	e.mu.Lock()
	defer e.mu.Unlock()
	return e.metrics
}

// SessionCount returns the number of tracked sessions including terminal
// sessions waiting for idle pruning.
func (e *Engine) SessionCount() int {
	e.mu.Lock()
	defer e.mu.Unlock()
	return len(e.sessions)
}

// ActiveSessionCount returns sessions that have not reached a terminal state.
func (e *Engine) ActiveSessionCount() int {
	e.mu.Lock()
	defer e.mu.Unlock()
	n := 0
	for _, s := range e.sessions {
		if !s.done {
			n++
		}
	}
	return n
}

// Close closes every open storage handle and discards all sessions.
func (e *Engine) Close() error {
	e.mu.Lock()
	defer e.mu.Unlock()
	if e.closed {
		return nil
	}
	e.closed = true
	var firstErr error
	for _, s := range e.sessions {
		if err := s.closeFiles(); err != nil && firstErr == nil {
			firstErr = err
		}
	}
	e.sessions = nil
	return firstErr
}

// Handle processes one datagram received from peer and returns the encoded
// reply datagrams to send to peer. A nil/empty result means no reply.
func (e *Engine) Handle(peer Peer, raw []byte) [][]byte {
	e.mu.Lock()
	defer e.mu.Unlock()
	if e.closed || e.sessions == nil {
		return nil
	}
	if len(raw) > e.policy.MaxDatagramBytes {
		e.metrics.MalformedPackets++
		return e.errorDatagrams(ErrCodeIllegalOperation, "datagram exceeds maximum allowed size")
	}

	pkt, err := Parse(raw)
	if err != nil {
		e.metrics.MalformedPackets++
		code := uint16(ErrCodeIllegalOperation)
		msg := "malformed TFTP packet"
		if we := AsWireError(err); we != nil {
			code = we.Code
			msg = we.Msg
		}
		return e.errorDatagrams(code, msg)
	}

	key := peer.key()
	sess := e.sessions[key]
	if sess == nil {
		switch pkt.Opcode {
		case OpRRQ:
			return e.handleRequest(peer, pkt, len(raw), dirRead)
		case OpWRQ:
			return e.handleRequest(peer, pkt, len(raw), dirWrite)
		case OpACK, OpDATA, OpOACK:
			// No session bound to this exact (IP, Port): never touch an
			// existing session for another TID; answer ERROR code 5.
			e.metrics.UnknownTID++
			return e.errorDatagrams(ErrCodeUnknownTID, "Unknown transfer ID")
		case OpERROR:
			// A peer ERROR for an unknown transfer needs no response.
			return nil
		default:
			return e.errorDatagrams(ErrCodeIllegalOperation, "unsupported TFTP opcode")
		}
	}

	if pkt.Opcode == OpRRQ || pkt.Opcode == OpWRQ {
		// A fresh request on an endpoint that already owns a session is a TID
		// reuse/confusion attempt; refuse rather than reset the state machine.
		return e.errorDatagrams(ErrCodeIllegalOperation, "transfer already active for this TID")
	}
	return sess.dispatch(e, pkt, e.now(), len(raw))
}

// Tick advances timer-driven retransmissions and prunes idle terminal
// sessions. It is safe to call periodically; the returned datagrams must be
// sent to their session peers (use Session.Peer to address them).
func (e *Engine) Tick() []OutboundDatagram {
	e.mu.Lock()
	defer e.mu.Unlock()
	if e.closed || e.sessions == nil {
		return nil
	}
	now := e.now()
	var out []OutboundDatagram
	for key, s := range e.sessions {
		if s.done {
			if now.Sub(s.lastActivity) >= e.policy.IdleTimeout {
				_ = s.closeFiles()
				delete(e.sessions, key)
			}
			continue
		}
		if s.dir == dirRead && s.state == stReadWaitACK && !now.Before(s.deadline) {
			if s.retries >= e.policy.MaxRetries {
				dgs := s.terminate(e, ErrCodeNotDefined, "transfer timed out: retransmission limit exceeded")
				for _, dg := range dgs {
					out = append(out, OutboundDatagram{Peer: s.peer, Data: dg})
				}
				continue
			}
			s.retries++
			e.metrics.Retransmissions++
			seq := s.ackSeq + 1
			if seq <= s.sentSeq {
				if block, data, rerr := s.readBlock(seq); rerr == nil {
					if dg, encErr := Encode(&Packet{Opcode: OpDATA, Block: block, Data: data}); encErr == nil {
						out = append(out, OutboundDatagram{Peer: s.peer, Data: dg})
						e.metrics.BytesSent += int64(len(dg))
					}
				}
			}
			s.deadline = now.Add(s.timeout)
			s.lastActivity = now
		}
	}
	return out
}

// Prune removes terminal sessions idle for at least the policy timeout and
// returns the number removed.
func (e *Engine) Prune(now time.Time) int {
	e.mu.Lock()
	defer e.mu.Unlock()
	removed := 0
	for key, s := range e.sessions {
		if s.done && now.Sub(s.lastActivity) >= e.policy.IdleTimeout {
			_ = s.closeFiles()
			delete(e.sessions, key)
			removed++
		}
	}
	return removed
}

// OutboundDatagram is an encoded reply addressed to Peer.
type OutboundDatagram struct {
	Peer Peer
	Data []byte
}

func (e *Engine) errorDatagrams(code uint16, msg string) [][]byte {
	dg, err := EncodeError(code, msg)
	if err != nil {
		return nil
	}
	return [][]byte{dg}
}

func (e *Engine) encodePacket(p *Packet) []byte {
	dg, err := Encode(p)
	if err != nil {
		return nil
	}
	return dg
}

func (e *Engine) removeSession(s *Session) {
	if cur, ok := e.sessions[s.key]; ok && cur == s {
		delete(e.sessions, s.key)
	}
}

// handleRequest validates and admits a new RRQ/WRQ and produces the first
// reply burst. The engine mutex is held by Handle.
func (e *Engine) handleRequest(peer Peer, pkt *Packet, rawLen int, dir direction) [][]byte {
	e.metrics.Requests++
	now := e.now()

	// 1. Strict filename normalization and root boundary.
	if resolver, ok := e.fs.(NameResolver); ok {
		if _, err := resolver.ResolveName(pkt.Filename); err != nil {
			e.metrics.PathRejections++
			return e.errorDatagrams(ErrCodeAccessViolation, "illegal or disallowed filename")
		}
	} else if err := ValidateFilename(pkt.Filename); err != nil {
		e.metrics.PathRejections++
		return e.errorDatagrams(ErrCodeAccessViolation, "illegal or disallowed filename")
	}

	// 2. Option framing semantics, duplicate smuggling, numeric/policy bounds.
	neg, err := ValidateOptions(pkt.Options, e.policy, dir == dirWrite)
	if err != nil {
		e.metrics.OptionRejections++
		code := uint16(ErrCodeBadOption)
		msg := "option negotiation rejected"
		if we := AsWireError(err); we != nil {
			code = we.Code
			msg = we.Msg
		}
		return e.errorDatagrams(code, msg)
	}

	// 3. Session capacity.
	active := 0
	for _, s := range e.sessions {
		if !s.done {
			active++
		}
	}
	if active >= e.policy.MaxSessions {
		return e.errorDatagrams(ErrCodeDiskFull, "server session capacity reached")
	}

	// 4. Open storage.
	sess := &Session{
		peer:         peer,
		key:          peer.key(),
		dir:          dir,
		policy:       e.policy,
		blockSize:    neg.BlockSize,
		window:       neg.WindowSize,
		timeout:      neg.Timeout,
		declaredSize: neg.TSize,
		writeSeq:     1,
		lastAckBlock: 0,
		createdAt:    now,
		lastActivity: now,
	}

	if dir == dirRead {
		rf, openErr := e.fs.OpenRead(pkt.Filename)
		if openErr != nil {
			if errors.Is(openErr, os.ErrNotExist) {
				return e.errorDatagrams(ErrCodeFileNotFound, "file not found")
			}
			return e.errorDatagrams(ErrCodeAccessViolation, "cannot open requested file")
		}
		sess.rf = rf
		sess.size = rf.Size()
		sess.initRead(sess.size)
		if neg.HasTSize {
			// For RRQ, tsize is a size query; OACK reports the real size.
			neg.Accepted = setTSizeOption(neg.Accepted, sess.size)
		}
	} else {
		wf, openErr := e.fs.OpenWrite(pkt.Filename, neg.TSize)
		if openErr != nil {
			return e.errorDatagrams(ErrCodeAccessViolation, "cannot open output file")
		}
		sess.wf = wf
	}

	e.sessions[sess.key] = sess
	e.metrics.SessionsCreated++

	// 5. Option negotiation response (OACK) or RFC 1350 first response.
	if len(neg.Accepted) > 0 {
		dg := e.encodePacket(&Packet{Opcode: OpOACK, Options: neg.Accepted})
		if dg == nil {
			e.removeSession(sess)
			_ = sess.closeFiles()
			return e.errorDatagrams(ErrCodeIllegalOperation, "failed to encode OACK")
		}
		if dir == dirRead {
			sess.state = stReadOptAck
		} else {
			sess.state = stWriteOptAck
		}
		return [][]byte{dg}
	}

	if dir == dirRead {
		return sess.pumpRead(e, now, rawLen)
	}

	// WRQ without negotiated options: ACK block 0 starts the write.
	sess.state = stWriteData
	return [][]byte{e.encodePacket(&Packet{Opcode: OpACK, Block: 0})}
}

func setTSizeOption(opts []Option, size int64) []Option {
	value := strconv.FormatInt(size, 10)
	for i := range opts {
		if strings.EqualFold(opts[i].Key, "tsize") {
			opts[i].Value = value
			return opts
		}
	}
	return append(opts, Option{Key: "tsize", Value: value})
}
