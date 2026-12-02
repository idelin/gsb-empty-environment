package nbd_test

import (
	"errors"
	"testing"

	"prescreen.local/ps-8f72e509ee/nbd"
)

type serverConn interface {
	Read([]byte) (int, error)
	Write([]byte) (int, error)
	Close() error
}

func runMalformedRead(t *testing.T, length uint32, serve func(srv serverConn, cookie uint64)) error {
	t.Helper()
	client, server := pipePair(t)
	conn := nbd.NewConn(client, true)
	defer conn.Close()

	errCh := make(chan error, 1)
	go func() {
		ctx, cancel := testCtx(t)
		defer cancel()
		buf := make([]byte, length)
		for i := range buf {
			buf[i] = 0xEE
		}
		errCh <- conn.ReadAt(ctx, buf, 0)
	}()

	_, _, cookie, _, gotLength, _ := readRequest(t, server)
	if gotLength != length {
		t.Fatalf("request length = %d, want %d", gotLength, length)
	}
	serve(server, cookie)

	select {
	case err := <-errCh:
		return err
	case <-waitTestDeadline(t):
		t.Fatal("malformed read hung instead of failing")
		return nil
	}
}

func waitTestDeadline(t *testing.T) <-chan struct{} {
	ctx, cancel := testCtx(t)
	t.Cleanup(cancel)
	return ctx.Done()
}

func assertProtocolError(t *testing.T, err error) {
	t.Helper()
	var protoErr nbd.ProtocolError
	if !errors.As(err, &protoErr) {
		t.Fatalf("expected ProtocolError, got %T: %v", err, err)
	}
}

func TestMalformedOverlappingFragments(t *testing.T) {
	err := runMalformedRead(t, 32, func(srv serverConn, cookie uint64) {
		_ = writeOffsetData(srv, cookie, 0, make([]byte, 16))
		_ = writeOffsetData(srv, cookie, 8, make([]byte, 16))
	})
	assertProtocolError(t, err)
}

func TestMalformedGapOnDone(t *testing.T) {
	err := runMalformedRead(t, 32, func(srv serverConn, cookie uint64) {
		_ = writeOffsetData(srv, cookie, 0, make([]byte, 10))
		_ = writeOffsetData(srv, cookie, 20, make([]byte, 12))
		_ = writeDone(srv, cookie)
	})
	assertProtocolError(t, err)
}

func TestMalformedFragmentPastEnd(t *testing.T) {
	err := runMalformedRead(t, 32, func(srv serverConn, cookie uint64) {
		_ = writeOffsetData(srv, cookie, 24, make([]byte, 16))
	})
	assertProtocolError(t, err)
}

func TestMalformedHoleOverlapsData(t *testing.T) {
	err := runMalformedRead(t, 32, func(srv serverConn, cookie uint64) {
		_ = writeOffsetData(srv, cookie, 0, make([]byte, 16))
		_ = writeOffsetHole(srv, cookie, 10, 8)
	})
	assertProtocolError(t, err)
}

func TestMalformedErrorOffsetUncovered(t *testing.T) {
	err := runMalformedRead(t, 32, func(srv serverConn, cookie uint64) {
		_ = writeOffsetData(srv, cookie, 0, make([]byte, 8))
		_ = writeErrorOffset(srv, cookie, nbd.ErrIO, "boom", 16)
	})
	assertProtocolError(t, err)
}

func TestMalformedDoneWithoutCoverage(t *testing.T) {
	err := runMalformedRead(t, 32, func(srv serverConn, cookie uint64) {
		_ = writeOffsetData(srv, cookie, 0, make([]byte, 16))
		_ = writeDone(srv, cookie)
	})
	assertProtocolError(t, err)
}

func TestMalformedNoneWithoutDoneFlag(t *testing.T) {
	err := runMalformedRead(t, 32, func(srv serverConn, cookie uint64) {
		_ = writeOffsetData(srv, cookie, 0, make([]byte, 32))
		// NONE chunk with the terminator bit deliberately cleared.
		_ = writeChunk(srv, 0, nbd.ReplyTypeNone, cookie, nil)
	})
	assertProtocolError(t, err)
}

func TestErrorOffsetValidBoundary(t *testing.T) {
	client, server := pipePair(t)
	conn := nbd.NewConn(client, true)
	defer conn.Close()

	srvErr := make(chan error, 4)
	go func() {
		_, _, cookie, _, length, _, rerr := serverReadRequest(server)
		report(srvErr, rerr)
		if rerr != nil {
			return
		}
		if length != 32 {
			report(srvErr, nbd.ProtocolError("bad length"))
			return
		}
		report(srvErr, writeOffsetData(server, cookie, 0, []byte{1, 2, 3, 4}))
		report(srvErr, writeErrorOffset(server, cookie, nbd.ErrIO, "partial", 4))
	}()

	ctx, cancel := testCtx(t)
	defer cancel()
	buf := make([]byte, 32)
	err := conn.ReadAt(ctx, buf, 0)
	var offErr *nbd.OffsetReplyError
	if !errors.As(err, &offErr) {
		t.Fatalf("expected OffsetReplyError, got %T: %v", err, err)
	}
	if offErr.Offset != 4 || offErr.Code != nbd.ErrIO || offErr.Message != "partial" {
		t.Fatalf("offset error = %+v", offErr)
	}
	if buf[0] != 1 || buf[1] != 2 || buf[2] != 3 || buf[3] != 4 {
		t.Fatalf("delivered partial data corrupted: %x", buf[:8])
	}
	assertServerOK(t, srvErr)
}
