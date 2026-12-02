package nbd_test

import (
	"context"
	"encoding/binary"
	"io"
	"net"
	"testing"
	"time"

	"prescreen.local/ps-8f72e509ee/nbd"
)

var be = binary.BigEndian

// pipePair returns both ends of an in-process NBD transport.
func pipePair(t *testing.T) (net.Conn, net.Conn) {
	t.Helper()
	client, server := net.Pipe()
	t.Cleanup(func() {
		client.Close()
		server.Close()
	})
	return client, server
}

// testCtx returns a context with a generous per-test deadline.
func testCtx(t *testing.T) (context.Context, context.CancelFunc) {
	t.Helper()
	return context.WithTimeout(context.Background(), 5*time.Second)
}

func mustRead(t *testing.T, r io.Reader, n int) []byte {
	t.Helper()
	buf := make([]byte, n)
	if _, err := io.ReadFull(r, buf); err != nil {
		t.Fatalf("read %d bytes: %v", n, err)
	}
	return buf
}

// readN reads exactly n bytes, for use inside server goroutines.
func readN(r io.Reader, n int) ([]byte, error) {
	buf := make([]byte, n)
	_, err := io.ReadFull(r, buf)
	if err != nil {
		return nil, err
	}
	return buf, nil
}

// readRequest decodes one 28-byte NBD request header plus any payload.
func readRequest(t *testing.T, r io.Reader) (flags, cmd uint16, cookie uint64, offset uint64, length uint32, payload []byte) {
	t.Helper()
	hdr := mustRead(t, r, 28)
	if be.Uint32(hdr[0:4]) != nbd.RequestMagic {
		t.Fatalf("bad request magic: %#x", be.Uint32(hdr[0:4]))
	}
	flags = be.Uint16(hdr[4:6])
	cmd = be.Uint16(hdr[6:8])
	cookie = be.Uint64(hdr[8:16])
	offset = be.Uint64(hdr[16:24])
	length = be.Uint32(hdr[24:28])
	if cmd == nbd.CmdWrite && length > 0 {
		payload = mustRead(t, r, int(length))
	}
	return
}

// serverReadRequest is readRequest for helper goroutines: failures are
// returned instead of failing the test from a non-test goroutine.
func serverReadRequest(r io.Reader) (flags, cmd uint16, cookie uint64, offset uint64, length uint32, payload []byte, err error) {
	hdr := make([]byte, 28)
	if _, err = io.ReadFull(r, hdr); err != nil {
		return
	}
	if be.Uint32(hdr[0:4]) != nbd.RequestMagic {
		err = nbd.ProtocolError("bad request magic")
		return
	}
	flags = be.Uint16(hdr[4:6])
	cmd = be.Uint16(hdr[6:8])
	cookie = be.Uint64(hdr[8:16])
	offset = be.Uint64(hdr[16:24])
	length = be.Uint32(hdr[24:28])
	if cmd == nbd.CmdWrite && length > 0 {
		payload = make([]byte, length)
		if _, err = io.ReadFull(r, payload); err != nil {
			return
		}
	}
	return
}

// report sends err into ch unless it already holds a failure.
func report(ch chan error, err error) {
	if err == nil {
		return
	}
	select {
	case ch <- err:
	default:
	}
}

func writeSimpleReply(w io.Writer, errCode uint32, cookie uint64, data []byte) error {
	hdr := make([]byte, 16)
	be.PutUint32(hdr[0:4], nbd.SimpleReplyMagic)
	be.PutUint32(hdr[4:8], errCode)
	be.PutUint64(hdr[8:16], cookie)
	if _, err := w.Write(hdr); err != nil {
		return err
	}
	if len(data) > 0 {
		if _, err := w.Write(data); err != nil {
			return err
		}
	}
	return nil
}

func writeChunk(w io.Writer, flags, typ uint16, cookie uint64, payload []byte) error {
	hdr := make([]byte, 20)
	be.PutUint32(hdr[0:4], nbd.StructuredReplyMagic)
	be.PutUint16(hdr[4:6], flags)
	be.PutUint16(hdr[6:8], typ)
	be.PutUint64(hdr[8:16], cookie)
	be.PutUint32(hdr[16:20], uint32(len(payload)))
	if _, err := w.Write(hdr); err != nil {
		return err
	}
	if _, err := w.Write(payload); err != nil {
		return err
	}
	return nil
}

func writeDone(w io.Writer, cookie uint64) error {
	return writeChunk(w, nbd.ReplyFlagDone, nbd.ReplyTypeNone, cookie, nil)
}

func writeOffsetData(w io.Writer, cookie, relOffset uint64, data []byte) error {
	payload := make([]byte, 8+len(data))
	be.PutUint64(payload[0:8], relOffset)
	copy(payload[8:], data)
	return writeChunk(w, 0, nbd.ReplyTypeOffsetData, cookie, payload)
}

func writeOffsetHole(w io.Writer, cookie, relOffset, length uint64) error {
	payload := make([]byte, 16)
	be.PutUint64(payload[0:8], relOffset)
	be.PutUint64(payload[8:16], length)
	return writeChunk(w, 0, nbd.ReplyTypeOffsetHole, cookie, payload)
}

func writeErrorOffset(w io.Writer, cookie uint64, code uint32, msg string, relOffset uint64) error {
	payload := make([]byte, 6+len(msg)+8)
	be.PutUint32(payload[0:4], code)
	be.PutUint16(payload[4:6], uint16(len(msg)))
	copy(payload[6:], msg)
	be.PutUint64(payload[6+len(msg):], relOffset)
	return writeChunk(w, nbd.ReplyFlagDone, nbd.ReplyTypeErrorOffset, cookie, payload)
}

func writeBlockStatus(w io.Writer, cookie uint64, contextID uint32, extents []nbd.Extent) error {
	payload := make([]byte, 4+8*len(extents))
	be.PutUint32(payload[0:4], contextID)
	i := 4
	for _, e := range extents {
		be.PutUint32(payload[i:i+4], e.Length)
		be.PutUint32(payload[i+4:i+8], e.Flags)
		i += 8
	}
	return writeChunk(w, 0, nbd.ReplyTypeBlockStatus, cookie, payload)
}

// mockHandshake answers the fixed-newstyle negotiation driven by nbd.Dial.
// It must run in its own goroutine; protocol problems are sent to errCh.
func mockHandshake(srv net.Conn, exportSize uint64, metaQueries []string, errCh chan error) {
	greeting := make([]byte, 18)
	be.PutUint64(greeting[0:8], nbd.HandshakeMagic)
	be.PutUint16(greeting[16:18], nbd.HandshakeFlagFixedNewstyle)
	if _, err := srv.Write(greeting); err != nil {
		report(errCh, err)
		return
	}
	clientFlags, err := readN(srv, 4)
	if err != nil {
		report(errCh, err)
		return
	}
	if be.Uint32(clientFlags) != nbd.ClientFlagFixedNewstyle {
		report(errCh, nbd.ProtocolError("bad client flags"))
		return
	}
	ihave := make([]byte, 8+124)
	be.PutUint64(ihave[0:8], nbd.IHaveOptMagic)
	if _, err := srv.Write(ihave); err != nil {
		report(errCh, err)
		return
	}

	for {
		hdr, err := readN(srv, 16)
		if err != nil {
			report(errCh, err)
			return
		}
		if be.Uint64(hdr[0:8]) != nbd.IHaveOptMagic {
			report(errCh, nbd.ProtocolError("bad option magic"))
			return
		}
		opt := be.Uint32(hdr[8:12])
		optLen := be.Uint32(hdr[12:16])
		body, err := readN(srv, int(optLen))
		if err != nil {
			report(errCh, err)
			return
		}

		reply := func(typ uint32, payload []byte) {
			out := make([]byte, 16+len(payload))
			be.PutUint64(out[0:8], nbd.OptionReplyMagic)
			be.PutUint32(out[8:12], typ)
			be.PutUint32(out[12:16], uint32(len(payload)))
			copy(out[16:], payload)
			if _, err := srv.Write(out); err != nil {
				report(errCh, err)
			}
		}

		switch opt {
		case nbd.OptGo:
			info := make([]byte, 2+10)
			be.PutUint16(info[0:2], nbd.InfoExport)
			be.PutUint64(info[2:10], exportSize)
			be.PutUint16(info[10:12], nbd.FlagSendFlush|nbd.FlagSendFUA|nbd.FlagSendTrim|nbd.FlagSendWriteZeros)
			reply(nbd.RepInfo, info)
			bs := make([]byte, 2+12)
			be.PutUint16(bs[0:2], nbd.InfoBlockSize)
			be.PutUint32(bs[2:6], 1)
			be.PutUint32(bs[6:10], 4096)
			be.PutUint32(bs[10:14], 1<<20)
			reply(nbd.RepInfo, bs)
			reply(nbd.RepAck, nil)
		case nbd.OptStructuredReply:
			reply(nbd.RepAck, nil)
		case nbd.OptSetMetaContext:
			_ = body
			for i, name := range metaQueries {
				payload := make([]byte, 8+len(name))
				be.PutUint32(payload[0:4], uint32(i+1))
				be.PutUint32(payload[4:8], uint32(len(name)))
				copy(payload[8:], name)
				reply(nbd.RepMetaContext, payload)
			}
			reply(nbd.RepAck, nil)
			return
		case nbd.OptAbort:
			return
		default:
			report(errCh, nbd.ProtocolError("unexpected option"))
			return
		}
	}
}
