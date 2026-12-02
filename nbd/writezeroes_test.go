package nbd_test

import (
	"testing"

	"prescreen.local/ps-8f72e509ee/nbd"
)

func TestWriteZeroesNoHoleFlag(t *testing.T) {
	client, server := pipePair(t)
	conn := nbd.NewConn(client, true)
	defer conn.Close()

	srvErr := make(chan error, 4)
	go func() {
		flags, cmd, cookie, offset, length, _, rerr := serverReadRequest(server)
		report(srvErr, rerr)
		if rerr != nil {
			return
		}
		if cmd != nbd.CmdWriteZeroes {
			report(srvErr, nbd.ProtocolError("bad command"))
			return
		}
		if flags&nbd.CmdFlagNoHole == 0 {
			report(srvErr, nbd.ProtocolError("NO_HOLE missing"))
			return
		}
		if flags&nbd.CmdFlagFUA != 0 {
			report(srvErr, nbd.ProtocolError("unexpected FUA"))
			return
		}
		if offset != 4096 || length != 8192 {
			report(srvErr, nbd.ProtocolError("bad range"))
			return
		}
		report(srvErr, writeSimpleReply(server, 0, cookie, nil))
	}()

	ctx, cancel := testCtx(t)
	defer cancel()
	if err := conn.WriteZeroes(ctx, 4096, 8192, true, false); err != nil {
		t.Fatalf("WriteZeroes: %v", err)
	}
	assertServerOK(t, srvErr)
}

func TestWriteZeroesFUAAndSparse(t *testing.T) {
	client, server := pipePair(t)
	conn := nbd.NewConn(client, true)
	defer conn.Close()

	srvErr := make(chan error, 4)
	go func() {
		// Sparse write zeroes: no command flags at all.
		flags, cmd, cookie, _, length, _, rerr := serverReadRequest(server)
		report(srvErr, rerr)
		if rerr != nil {
			return
		}
		if cmd != nbd.CmdWriteZeroes || flags != 0 {
			report(srvErr, nbd.ProtocolError("bad sparse request"))
			return
		}
		if length != 256 {
			report(srvErr, nbd.ProtocolError("bad length"))
			return
		}
		report(srvErr, writeSimpleReply(server, 0, cookie, nil))

		// FUA variant.
		flags, cmd, cookie, _, _, _, rerr = serverReadRequest(server)
		report(srvErr, rerr)
		if rerr != nil {
			return
		}
		if cmd != nbd.CmdWriteZeroes || flags&nbd.CmdFlagFUA == 0 {
			report(srvErr, nbd.ProtocolError("bad fua request"))
			return
		}
		report(srvErr, writeSimpleReply(server, 0, cookie, nil))
	}()

	ctx, cancel := testCtx(t)
	defer cancel()
	if err := conn.WriteZeroes(ctx, 0, 256, false, false); err != nil {
		t.Fatalf("sparse WriteZeroes: %v", err)
	}
	if err := conn.WriteZeroes(ctx, 256, 256, false, true); err != nil {
		t.Fatalf("fua WriteZeroes: %v", err)
	}
	assertServerOK(t, srvErr)
}

// TestHoleReadbackZeroes verifies an OFFSET_HOLE fragment deterministically
// fills zeroes even when the destination was pre-populated with non-zero data.
func TestHoleReadbackZeroes(t *testing.T) {
	client, server := pipePair(t)
	conn := nbd.NewConn(client, true)
	defer conn.Close()

	srvErr := make(chan error, 4)
	go func() {
		_, cmd, cookie, _, length, _, rerr := serverReadRequest(server)
		report(srvErr, rerr)
		if rerr != nil {
			return
		}
		if cmd != nbd.CmdRead || length != 256 {
			report(srvErr, nbd.ProtocolError("bad read request"))
			return
		}
		// Half data, half hole, emitted high offset first.
		report(srvErr, writeOffsetHole(server, cookie, 128, 128))
		report(srvErr, writeOffsetData(server, cookie, 0, make([]byte, 128)))
		report(srvErr, writeDone(server, cookie))
	}()

	ctx, cancel := testCtx(t)
	defer cancel()
	buf := make([]byte, 256)
	for i := range buf {
		buf[i] = 0xFF
	}
	if err := conn.ReadAt(ctx, buf, 0); err != nil {
		t.Fatalf("ReadAt: %v", err)
	}
	for i, v := range buf {
		if v != 0 {
			t.Fatalf("byte %d = %#x, want zero", i, v)
		}
	}
	assertServerOK(t, srvErr)
}

func assertServerOK(t *testing.T, ch chan error) {
	t.Helper()
	select {
	case err := <-ch:
		t.Fatalf("mock server: %v", err)
	default:
	}
}
