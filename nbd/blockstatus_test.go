package nbd_test

import (
	"errors"
	"testing"

	"prescreen.local/ps-8f72e509ee/nbd"
)

func TestBlockStatusValidMergedExtents(t *testing.T) {
	client, server := pipePair(t)
	conn := nbd.NewConn(client, true)
	defer conn.Close()

	srvErr := make(chan error, 8)
	go func() {
		_, cmd, cookie, offset, length, _, rerr := serverReadRequest(server)
		report(srvErr, rerr)
		if rerr != nil {
			return
		}
		if cmd != nbd.CmdBlockStatus || offset != 0 || length != 4096 {
			report(srvErr, nbd.ProtocolError("unexpected block status request"))
			return
		}
		// Adjacent same-flag extents that must be merged, plus an allocated tail.
		report(srvErr, writeBlockStatus(server, cookie, 1, []nbd.Extent{
			{Length: 1024, Flags: nbd.ExtentHole | nbd.ExtentZero},
			{Length: 1024, Flags: nbd.ExtentHole | nbd.ExtentZero},
			{Length: 2048, Flags: 0},
		}))
		report(srvErr, writeDone(server, cookie))
	}()

	ctx, cancel := testCtx(t)
	defer cancel()
	res, err := conn.BlockStatus(ctx, 0, 4096)
	if err != nil {
		t.Fatalf("BlockStatus: %v", err)
	}
	extents := res[1]
	if len(extents) != 2 {
		t.Fatalf("merged extents = %+v", extents)
	}
	if extents[0].Length != 2048 || extents[0].Flags != nbd.ExtentHole|nbd.ExtentZero {
		t.Fatalf("hole extent = %+v", extents[0])
	}
	if extents[1].Length != 2048 || extents[1].Flags != 0 {
		t.Fatalf("allocated extent = %+v", extents[1])
	}
	select {
	case err := <-srvErr:
		t.Fatalf("mock server: %v", err)
	default:
	}
}

func TestBlockStatusMultipleContexts(t *testing.T) {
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
		if length != 1024 {
			report(srvErr, nbd.ProtocolError("bad length"))
			return
		}
		report(srvErr, writeBlockStatus(server, cookie, 1, []nbd.Extent{{Length: 1024, Flags: 0}}))
		report(srvErr, writeBlockStatus(server, cookie, 2, []nbd.Extent{{Length: 512, Flags: nbd.ExtentZero}, {Length: 512, Flags: 0}}))
		report(srvErr, writeDone(server, cookie))
	}()

	ctx, cancel := testCtx(t)
	defer cancel()
	res, err := conn.BlockStatus(ctx, 0, 1024)
	if err != nil {
		t.Fatalf("BlockStatus: %v", err)
	}
	if len(res) != 2 || len(res[1]) != 1 || len(res[2]) != 2 {
		t.Fatalf("unexpected result: %+v", res)
	}
	select {
	case err := <-srvErr:
		t.Fatalf("mock server: %v", err)
	default:
	}
}

func TestBlockStatusRejectsUnderLength(t *testing.T) {
	client, server := pipePair(t)
	conn := nbd.NewConn(client, true)
	defer conn.Close()

	errCh := make(chan error, 1)
	go func() {
		ctx, cancel := testCtx(t)
		defer cancel()
		_, err := conn.BlockStatus(ctx, 0, 4096)
		errCh <- err
	}()

	_, _, cookie, _, _, _, rerr := serverReadRequest(server)
	if rerr != nil {
		t.Fatalf("server read: %v", rerr)
	}
	// The client rejects the under-length chunk on arrival and tears down the
	// transport, so the terminator write may fail legitimately.
	_ = writeBlockStatus(server, cookie, 1, []nbd.Extent{{Length: 2048, Flags: 0}})
	_ = writeDone(server, cookie)

	assertProtocolError(t, <-errCh)
}

func TestBlockStatusTruncatesOverflow(t *testing.T) {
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
		if length != 4096 {
			report(srvErr, nbd.ProtocolError("bad length"))
			return
		}
		// Final extent crosses the 4096 boundary; it must be truncated.
		report(srvErr, writeBlockStatus(server, cookie, 1, []nbd.Extent{
			{Length: 2048, Flags: 0},
			{Length: 4096, Flags: nbd.ExtentHole},
		}))
		report(srvErr, writeDone(server, cookie))
	}()

	ctx, cancel := testCtx(t)
	defer cancel()
	res, err := conn.BlockStatus(ctx, 0, 4096)
	if err != nil {
		t.Fatalf("BlockStatus: %v", err)
	}
	if len(res[1]) != 2 || res[1][1].Length != 2048 {
		t.Fatalf("truncation failed: %+v", res[1])
	}
	select {
	case err := <-srvErr:
		t.Fatalf("mock server: %v", err)
	default:
	}
}

func TestBlockStatusRejectsZeroExtent(t *testing.T) {
	client, server := pipePair(t)
	conn := nbd.NewConn(client, true)
	defer conn.Close()

	errCh := make(chan error, 1)
	go func() {
		ctx, cancel := testCtx(t)
		defer cancel()
		_, err := conn.BlockStatus(ctx, 0, 1024)
		errCh <- err
	}()

	_, _, cookie, _, _, _, rerr := serverReadRequest(server)
	if rerr != nil {
		t.Fatalf("server read: %v", rerr)
	}
	if err := writeBlockStatus(server, cookie, 1, []nbd.Extent{
		{Length: 0, Flags: 0},
		{Length: 1024, Flags: 0},
	}); err != nil {
		t.Fatalf("write block status: %v", err)
	}

	assertProtocolError(t, <-errCh)
}

func TestBlockStatusRequiresStructured(t *testing.T) {
	client, _ := pipePair(t)
	conn := nbd.NewConn(client, false)
	defer conn.Close()
	ctx, cancel := testCtx(t)
	defer cancel()
	if _, err := conn.BlockStatus(ctx, 0, 512); err == nil {
		t.Fatal("expected error for block status without structured replies")
	}
}

func TestSimpleReadAndBasicCommands(t *testing.T) {
	client, server := pipePair(t)
	conn := nbd.NewConn(client, false)
	defer conn.Close()

	// net.Pipe is unbuffered, so the server must answer each request before
	// the client can finish sending the next one (strict lockstep).
	srvErr := make(chan error, 8)
	go func() {
		flags, cmd, cookie, offset, length, payload, rerr := serverReadRequest(server)
		report(srvErr, rerr)
		if rerr == nil && (cmd != nbd.CmdWrite || flags&nbd.CmdFlagFUA == 0 ||
			offset != 64 || length != 16 || string(payload) != "hello, nbd!!!!!!") {
			report(srvErr, nbd.ProtocolError("bad write request"))
		}
		report(srvErr, writeSimpleReply(server, 0, cookie, nil))

		flags, cmd, cookie, _, length, _, rerr = serverReadRequest(server)
		report(srvErr, rerr)
		if rerr == nil && (cmd != nbd.CmdFlush || flags != 0 || length != 0) {
			report(srvErr, nbd.ProtocolError("bad flush request"))
		}
		report(srvErr, writeSimpleReply(server, 0, cookie, nil))

		_, cmd, cookie, offset, length, _, rerr = serverReadRequest(server)
		report(srvErr, rerr)
		if rerr == nil && (cmd != nbd.CmdDiscard || offset != 512 || length != 1024) {
			report(srvErr, nbd.ProtocolError("bad discard request"))
		}
		report(srvErr, writeSimpleReply(server, 0, cookie, nil))

		_, cmd, cookie, offset, length, _, rerr = serverReadRequest(server)
		report(srvErr, rerr)
		if rerr == nil && (cmd != nbd.CmdRead || offset != 128 || length != 8) {
			report(srvErr, nbd.ProtocolError("bad read request"))
		}
		report(srvErr, writeSimpleReply(server, 0, cookie, []byte("ABCDEFGH")))

		_, _, cookie, _, _, _, rerr = serverReadRequest(server)
		report(srvErr, rerr)
		report(srvErr, writeSimpleReply(server, nbd.ErrIO, cookie, nil))
	}()

	ctx, cancel := testCtx(t)
	defer cancel()
	if err := conn.WriteAtFUA(ctx, []byte("hello, nbd!!!!!!"), 64); err != nil {
		t.Fatalf("WriteAtFUA: %v", err)
	}
	if err := conn.Flush(ctx); err != nil {
		t.Fatalf("Flush: %v", err)
	}
	if err := conn.Discard(ctx, 512, 1024); err != nil {
		t.Fatalf("Discard: %v", err)
	}
	buf := make([]byte, 8)
	if err := conn.ReadAt(ctx, buf, 128); err != nil {
		t.Fatalf("ReadAt: %v", err)
	}
	if string(buf) != "ABCDEFGH" {
		t.Fatalf("simple read data = %q", buf)
	}
	err := conn.ReadAt(ctx, make([]byte, 4), 256)
	var replyErr *nbd.ReplyError
	if !errors.As(err, &replyErr) || replyErr.Code != nbd.ErrIO {
		t.Fatalf("expected ReplyError IO, got %T: %v", err, err)
	}
	assertServerOK(t, srvErr)
}
