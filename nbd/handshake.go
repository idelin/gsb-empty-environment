package nbd

import (
	"context"
	"io"
)

// Handshaker drives the fixed-newstyle negotiation phase over a connection.
type Handshaker struct {
	rw io.ReadWriter
}

// NewHandshaker wraps an established byte stream for NBD negotiation.
func NewHandshaker(rw io.ReadWriter) *Handshaker {
	return &Handshaker{rw: rw}
}

// Greet performs the initial four-part greeting: server magic/flags, client
// fixed-newstyle flag, then the server options magic with 124 zero bytes.
func (h *Handshaker) Greet(ctx context.Context) (serverFlags uint16, err error) {
	header := make([]byte, 18)
	if err = readFull(ctx, h.rw, header); err != nil {
		return 0, err
	}
	if order.Uint64(header[0:8]) != HandshakeMagic {
		return 0, ProtocolError("bad server handshake magic")
	}
	serverFlags = order.Uint16(header[16:18])
	if serverFlags&HandshakeFlagFixedNewstyle == 0 {
		return 0, ProtocolError("server does not support fixed newstyle negotiation")
	}
	client := make([]byte, 4)
	order.PutUint32(client, ClientFlagFixedNewstyle)
	if err = writeAll(ctx, h.rw, client); err != nil {
		return 0, err
	}
	rest := make([]byte, 8+124)
	if err = readFull(ctx, h.rw, rest); err != nil {
		return 0, err
	}
	if order.Uint64(rest[0:8]) != IHaveOptMagic {
		return 0, ProtocolError("bad IHAVEOPT magic")
	}
	return serverFlags, nil
}

// SendOption writes one client option frame.
func (h *Handshaker) SendOption(ctx context.Context, opt OptionRequest) error {
	buf, err := opt.MarshalBinary()
	if err != nil {
		return err
	}
	return writeAll(ctx, h.rw, buf)
}

// ReadReply reads the next server option reply.
func (h *Handshaker) ReadReply(ctx context.Context) (OptionReply, error) {
	type result struct {
		reply OptionReply
		err   error
	}
	ch := make(chan result, 1)
	go func() {
		reply, err := ReadOptionReply(h.rw)
		ch <- result{reply, err}
	}()
	select {
	case <-ctx.Done():
		return OptionReply{}, ctx.Err()
	case res := <-ch:
		return res.reply, res.err
	}
}

func optionError(opt uint32, reply OptionReply) error {
	msg := ""
	if len(reply.Payload) >= 2 {
		msgLen := order.Uint16(reply.Payload[0:2])
		if int(msgLen)+2 <= len(reply.Payload) {
			msg = string(reply.Payload[2 : 2+msgLen])
		}
	}
	return &OptionError{Option: opt, Reply: reply.Type, Message: msg}
}

// Go runs NBD_OPT_GO for export, requesting INFO_EXPORT and INFO_BLOCK_SIZE,
// and returns the negotiated export description.
func (h *Handshaker) Go(ctx context.Context, export string) (ExportInfo, error) {
	payload := GoPayload(export, InfoExport, InfoBlockSize)
	if err := h.SendOption(ctx, OptionRequest{Type: OptGo, Payload: payload}); err != nil {
		return ExportInfo{}, err
	}

	var info ExportInfo
	var sawExport bool
	for {
		reply, err := h.ReadReply(ctx)
		if err != nil {
			return ExportInfo{}, err
		}
		if reply.IsError() {
			return ExportInfo{}, optionError(OptGo, reply)
		}
		switch reply.Type {
		case RepInfo:
			if len(reply.Payload) < 2 {
				return ExportInfo{}, ProtocolError("short NBD_REP_INFO payload")
			}
			kind := order.Uint16(reply.Payload[0:2])
			body := reply.Payload[2:]
			switch kind {
			case InfoExport:
				size, flags, perr := ParseExportInfo(body)
				if perr != nil {
					return ExportInfo{}, perr
				}
				info.Size, info.Flags, sawExport = size, flags, true
			case InfoBlockSize:
				min, pref, max, perr := ParseBlockSizeInfo(body)
				if perr != nil {
					return ExportInfo{}, perr
				}
				info.MinBlockSize, info.PreferredSize, info.MaxBlockSize = min, pref, max
			default:
				// Unknown info descriptors are tolerated per protocol rules.
			}
		case RepAck:
			if !sawExport {
				return ExportInfo{}, ProtocolError("NBD_OPT_GO completed without INFO_EXPORT")
			}
			return info, nil
		default:
			return ExportInfo{}, ProtocolError("unexpected option reply during NBD_OPT_GO")
		}
	}
}

// EnableStructuredReply negotiates NBD_OPT_STRUCTURED_REPLY, which must be
// acknowledged with NBD_REP_ACK before any structured chunks may be sent.
func (h *Handshaker) EnableStructuredReply(ctx context.Context) error {
	if err := h.SendOption(ctx, OptionRequest{Type: OptStructuredReply}); err != nil {
		return err
	}
	reply, err := h.ReadReply(ctx)
	if err != nil {
		return err
	}
	if reply.IsError() {
		return optionError(OptStructuredReply, reply)
	}
	if reply.Type != RepAck {
		return ProtocolError("expected NBD_REP_ACK for NBD_OPT_STRUCTURED_REPLY")
	}
	return nil
}

// SetMetaContext negotiates NBD_OPT_SET_META_CONTEXT and returns every
// NBD_REP_META_CONTEXT the server accepted (identified by its numeric id).
func (h *Handshaker) SetMetaContext(ctx context.Context, export string, queries []string) ([]MetaContext, error) {
	payload := MetaContextRequestPayload(export, queries)
	if err := h.SendOption(ctx, OptionRequest{Type: OptSetMetaContext, Payload: payload}); err != nil {
		return nil, err
	}
	contexts := make([]MetaContext, 0, len(queries))
	for {
		reply, err := h.ReadReply(ctx)
		if err != nil {
			return nil, err
		}
		if reply.IsError() {
			return nil, optionError(OptSetMetaContext, reply)
		}
		switch reply.Type {
		case RepMetaContext:
			mc, perr := ParseMetaContext(reply.Payload)
			if perr != nil {
				return nil, perr
			}
			contexts = append(contexts, mc)
		case RepAck:
			return contexts, nil
		default:
			return nil, ProtocolError("unexpected option reply during NBD_OPT_SET_META_CONTEXT")
		}
	}
}

// Abort sends NBD_OPT_ABORT; the server is expected to close the connection.
func (h *Handshaker) Abort(ctx context.Context) error {
	return h.SendOption(ctx, OptionRequest{Type: OptAbort})
}

func writeAll(ctx context.Context, w io.Writer, buf []byte) error {
	type result struct{ err error }
	ch := make(chan result, 1)
	go func() {
		_, err := w.Write(buf)
		ch <- result{err}
	}()
	select {
	case <-ctx.Done():
		return ctx.Err()
	case res := <-ch:
		return res.err
	}
}

func readFull(ctx context.Context, r io.Reader, buf []byte) error {
	type result struct{ err error }
	ch := make(chan result, 1)
	go func() {
		_, err := io.ReadFull(r, buf)
		ch <- result{err}
	}()
	select {
	case <-ctx.Done():
		return ctx.Err()
	case res := <-ch:
		return res.err
	}
}
