package nbd

import (
	"context"
	"errors"
	"io"
	"math"
	"net"
	"sync"
)

// ErrClosed is returned after the NBD connection has been torn down.
var ErrClosed = errors.New("nbd: connection closed")

// inflight tracks one request whose structured or simple reply has not yet
// fully arrived. All fields are driven by the single reader goroutine except
// the registration done by the issuing goroutine.
type inflight struct {
	kind      uint16
	length    uint32
	dst       []byte
	asm       *readAssembler
	bs        *blockStatusAssembler
	bsResult  map[uint32][]Extent
	finalSeen bool
	done      chan struct{}
	err       error
}

// Conn is an NBD transmission-phase connection. Many goroutines may issue
// commands concurrently; the internal reader goroutine demultiplexes replies
// by their 64-bit cookie and reassembles interleaved structured fragments.
type Conn struct {
	rw         io.ReadWriteCloser
	structured bool

	writeMu  sync.Mutex
	mu       sync.Mutex
	pending  map[uint64]*inflight
	cookie   uint64
	closed   bool
	closeErr error
}

// NewConn starts the reply demultiplexer over an already-negotiated
// connection. structured must match the NBD_OPT_STRUCTURED_REPLY result.
func NewConn(rw io.ReadWriteCloser, structured bool) *Conn {
	c := &Conn{
		rw:         rw,
		structured: structured,
		pending:    make(map[uint64]*inflight),
		cookie:     1,
	}
	go c.serveLoop()
	return c
}

// DialConfig configures the fixed-newstyle handshake used by Dial.
type DialConfig struct {
	// Export is the export name presented in NBD_OPT_GO.
	Export string
	// StructuredReplies must be true: this client always negotiates
	// NBD_OPT_STRUCTURED_REPLY, which is required for fragment reassembly
	// and NBD_CMD_BLOCK_STATUS.
	StructuredReplies bool
	// MetaQueries are metadata context names for NBD_OPT_SET_META_CONTEXT,
	// e.g. []string{"base:allocation"}.
	MetaQueries []string
}

// Dial performs the full fixed-newstyle negotiation on conn and returns the
// transmission-phase connection plus the negotiated export/metadata details.
func Dial(ctx context.Context, conn net.Conn, cfg DialConfig) (*Conn, ExportInfo, []MetaContext, error) {
	hs := NewHandshaker(conn)
	if _, err := hs.Greet(ctx); err != nil {
		conn.Close()
		return nil, ExportInfo{}, nil, err
	}
	info, err := hs.Go(ctx, cfg.Export)
	if err != nil {
		conn.Close()
		return nil, ExportInfo{}, nil, err
	}
	if !cfg.StructuredReplies {
		conn.Close()
		return nil, ExportInfo{}, nil, ProtocolError("structured replies are mandatory for this client")
	}
	if err := hs.EnableStructuredReply(ctx); err != nil {
		conn.Close()
		return nil, ExportInfo{}, nil, err
	}
	var meta []MetaContext
	if len(cfg.MetaQueries) > 0 {
		meta, err = hs.SetMetaContext(ctx, cfg.Export, cfg.MetaQueries)
		if err != nil {
			conn.Close()
			return nil, ExportInfo{}, nil, err
		}
	}
	return NewConn(conn, true), info, meta, nil
}

// serveLoop is the single reader goroutine: every reply frame is consumed and
// dispatched here so concurrent commands never corrupt each other's stream.
func (c *Conn) serveLoop() {
	var magicBuf [4]byte
	for {
		if _, err := io.ReadFull(c.rw, magicBuf[:]); err != nil {
			c.failAll(err)
			return
		}
		switch order.Uint32(magicBuf[:]) {
		case SimpleReplyMagic:
			if err := c.handleSimpleReply(); err != nil {
				c.failAll(err)
				return
			}
		case StructuredReplyMagic:
			if err := c.handleStructuredChunk(); err != nil {
				c.failAll(err)
				return
			}
		default:
			c.failAll(ProtocolError("unknown reply magic"))
			return
		}
	}
}

func (c *Conn) finishLocked(cookie uint64, in *inflight, err error) {
	delete(c.pending, cookie)
	in.err = err
	close(in.done)
}

// handleSimpleReply consumes the 12 header bytes following the magic and, for
// successful reads, the inline data payload.
func (c *Conn) handleSimpleReply() error {
	header := make([]byte, 12)
	if _, err := io.ReadFull(c.rw, header); err != nil {
		return err
	}
	errCode := order.Uint32(header[0:4])
	cookie := order.Uint64(header[4:12])

	c.mu.Lock()
	defer c.mu.Unlock()
	in, ok := c.pending[cookie]
	if !ok {
		return ProtocolError("simple reply for unknown or completed cookie")
	}
	if errCode != 0 {
		c.finishLocked(cookie, in, &ReplyError{Code: errCode})
		return nil
	}
	if in.kind == CmdRead {
		if in.dst == nil || uint32(len(in.dst)) != in.length {
			return ProtocolError("simple read reply buffer size mismatch")
		}
		if _, err := io.ReadFull(c.rw, in.dst); err != nil {
			return err
		}
	}
	c.finishLocked(cookie, in, nil)
	return nil
}

// handleStructuredChunk consumes one chunk header + payload after the magic.
func (c *Conn) handleStructuredChunk() error {
	header := make([]byte, 16)
	if _, err := io.ReadFull(c.rw, header); err != nil {
		return err
	}
	chunk := StructuredChunk{
		Flags:  order.Uint16(header[0:2]),
		Type:   order.Uint16(header[2:4]),
		Cookie: order.Uint64(header[4:12]),
		Length: order.Uint32(header[12:16]),
	}
	chunk.Payload = make([]byte, chunk.Length)
	if _, err := io.ReadFull(c.rw, chunk.Payload); err != nil {
		return err
	}

	c.mu.Lock()
	defer c.mu.Unlock()
	in, ok := c.pending[chunk.Cookie]
	if !ok {
		return ProtocolError("structured chunk for unknown or completed cookie")
	}
	if in.finalSeen {
		return ProtocolError("fragment received after terminating chunk")
	}

	switch chunk.Type {
	case ReplyTypeNone:
		if chunk.Length != 0 {
			return ProtocolError("NONE terminator chunk must have no payload")
		}
		if !chunk.Done() {
			return ProtocolError("NONE terminator chunk must set NBD_REPLY_FLAG_DONE")
		}
		return c.finalizeLocked(chunk.Cookie, in)
	case ReplyTypeError:
		if !chunk.Done() {
			return ProtocolError("ERROR chunk must set NBD_REPLY_FLAG_DONE")
		}
		replyErr, perr := ParseErrorPayload(chunk.Payload)
		if perr != nil {
			return perr
		}
		in.finalSeen = true
		c.finishLocked(chunk.Cookie, in, &replyErr)
		return nil
	case ReplyTypeErrorOffset:
		if in.kind != CmdRead || in.asm == nil {
			return ProtocolError("ERROR_OFFSET chunk for non-read command")
		}
		if !chunk.Done() {
			return ProtocolError("ERROR_OFFSET chunk must set NBD_REPLY_FLAG_DONE")
		}
		replyErr, perr := ParseErrorOffsetPayload(chunk.Payload)
		if perr != nil {
			return perr
		}
		if replyErr.Offset > uint64(in.length) || !in.asm.prefixCovered(replyErr.Offset) {
			return ProtocolError("ERROR_OFFSET boundary not covered by prior fragments")
		}
		in.finalSeen = true
		c.finishLocked(chunk.Cookie, in, &replyErr)
		return nil
	case ReplyTypeOffsetData:
		if in.kind != CmdRead || in.asm == nil {
			return ProtocolError("OFFSET_DATA chunk for non-read command")
		}
		if chunk.Done() {
			return ProtocolError("data fragment must not set NBD_REPLY_FLAG_DONE")
		}
		p, perr := ParseOffsetData(chunk.Payload)
		if perr != nil {
			return perr
		}
		if p.Offset > math.MaxInt || uint64(len(p.Data)) > math.MaxInt {
			return ProtocolError("OFFSET_DATA range too large")
		}
		if perr := in.asm.addData(p.Offset, p.Data); perr != nil {
			return perr
		}
		return nil
	case ReplyTypeOffsetHole:
		if in.kind != CmdRead || in.asm == nil {
			return ProtocolError("OFFSET_HOLE chunk for non-read command")
		}
		if chunk.Done() {
			return ProtocolError("hole fragment must not set NBD_REPLY_FLAG_DONE")
		}
		offset, length, perr := ParseOffsetHole(chunk.Payload)
		if perr != nil {
			return perr
		}
		if offset > math.MaxInt || length > math.MaxInt {
			return ProtocolError("OFFSET_HOLE range too large")
		}
		if perr := in.asm.addHole(offset, length); perr != nil {
			return perr
		}
		return nil
	case ReplyTypeBlockStatus:
		if in.kind != CmdBlockStatus || in.bs == nil {
			return ProtocolError("BLOCK_STATUS chunk for non-block-status command")
		}
		if chunk.Done() {
			return ProtocolError("block status fragment must not set NBD_REPLY_FLAG_DONE")
		}
		contextID, extents, perr := in.bs.addChunk(chunk.Payload)
		if perr != nil {
			return perr
		}
		in.bsResult[contextID] = extents
		return nil
	default:
		return ProtocolError("unknown structured reply chunk type")
	}
}

// finalizeLocked runs command-specific coverage checks when NONE arrives.
func (c *Conn) finalizeLocked(cookie uint64, in *inflight) error {
	in.finalSeen = true
	switch in.kind {
	case CmdRead:
		if in.asm == nil {
			return ProtocolError("structured terminator for non-structured read")
		}
		if err := in.asm.finish(); err != nil {
			return err
		}
	case CmdBlockStatus:
		if len(in.bsResult) == 0 || len(in.bsResult) != len(in.bs.contexts) {
			return ProtocolError("BLOCK_STATUS reply missing or incomplete")
		}
		for _, extents := range in.bsResult {
			var total uint64
			for _, e := range extents {
				total += uint64(e.Length)
			}
			if total != uint64(in.length) {
				return ProtocolError("BLOCK_STATUS extent length mismatch")
			}
		}
	default:
		return ProtocolError("structured terminator for unsupported command")
	}
	c.finishLocked(cookie, in, nil)
	return nil
}

// failAll tears down every in-flight request with err and closes the stream.
func (c *Conn) failAll(err error) {
	c.mu.Lock()
	defer c.mu.Unlock()
	if c.closed {
		return
	}
	c.closed = true
	c.closeErr = err
	for cookie, in := range c.pending {
		in.err = err
		close(in.done)
		delete(c.pending, cookie)
	}
	_ = c.rw.Close()
}

func (c *Conn) issue(ctx context.Context, cmd, flags uint16, offset uint64, length uint32, payload, dst []byte) (*inflight, error) {
	c.mu.Lock()
	if c.closed {
		c.mu.Unlock()
		return nil, ErrClosed
	}
	cookie := c.cookie
	c.cookie++
	if c.cookie == 0 {
		c.cookie = 1
	}
	in := &inflight{kind: cmd, length: length, dst: dst, done: make(chan struct{})}
	if cmd == CmdRead && c.structured {
		in.asm = newReadAssembler(dst)
	}
	if cmd == CmdBlockStatus {
		if !c.structured {
			c.mu.Unlock()
			return nil, ProtocolError("BLOCK_STATUS requires structured replies")
		}
		in.bs = newBlockStatusAssembler(length)
		in.bsResult = make(map[uint32][]Extent)
	}
	c.pending[cookie] = in
	c.mu.Unlock()

	req := Request{Flags: flags, Type: cmd, Cookie: cookie, Offset: offset, Length: length}
	header, err := req.MarshalBinary()
	if err != nil {
		c.remove(cookie, ErrClosed)
		return nil, err
	}
	buf := make([]byte, len(header)+len(payload))
	copy(buf, header)
	copy(buf[len(header):], payload)

	c.writeMu.Lock()
	werr := writeAll(ctx, c.rw, buf)
	c.writeMu.Unlock()
	if werr != nil {
		c.remove(cookie, ErrClosed)
		return nil, werr
	}
	return in, nil
}

func (c *Conn) remove(cookie uint64, err error) {
	c.mu.Lock()
	defer c.mu.Unlock()
	if in, ok := c.pending[cookie]; ok {
		in.err = err
		close(in.done)
		delete(c.pending, cookie)
	}
}

func (in *inflight) wait(ctx context.Context) error {
	select {
	case <-in.done:
		return in.err
	case <-ctx.Done():
		return ctx.Err()
	}
}

func validateRange(offset uint64, length uint64) error {
	if length > math.MaxUint32 {
		return ProtocolError("request length exceeds 32-bit NBD limit")
	}
	if length != 0 && offset > math.MaxUint64-length {
		return ProtocolError("request offset+length overflows export address space")
	}
	return nil
}

// Close abandons pending requests and closes the underlying byte stream.
func (c *Conn) Close() error {
	c.failAll(ErrClosed)
	return nil
}
