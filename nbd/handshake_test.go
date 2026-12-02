package nbd_test

import (
	"errors"
	"testing"

	"prescreen.local/ps-8f72e509ee/nbd"
)

func TestDialFullNegotiation(t *testing.T) {
	client, server := pipePair(t)
	srvErr := make(chan error, 1)
	go mockHandshake(server, 1<<20, []string{"base:allocation"}, srvErr)

	ctx, cancel := testCtx(t)
	defer cancel()
	conn, info, meta, err := nbd.Dial(ctx, client, nbd.DialConfig{
		Export:            "disk0",
		StructuredReplies: true,
		MetaQueries:       []string{"base:allocation"},
	})
	if err != nil {
		t.Fatalf("Dial: %v", err)
	}
	defer conn.Close()

	if info.Size != 1<<20 {
		t.Fatalf("export size = %d", info.Size)
	}
	if info.MinBlockSize != 1 || info.PreferredSize != 4096 || info.MaxBlockSize != 1<<20 {
		t.Fatalf("block sizes = %+v", info)
	}
	if info.Flags&nbd.FlagSendWriteZeros == 0 {
		t.Fatalf("export flags missing write-zeroes: %#x", info.Flags)
	}
	if len(meta) != 1 || meta[0].ID != 1 || meta[0].Context != "base:allocation" {
		t.Fatalf("meta contexts = %+v", meta)
	}
	select {
	case err := <-srvErr:
		t.Fatalf("mock server error: %v", err)
	default:
	}
}

func TestHandshakeOptionError(t *testing.T) {
	client, server := pipePair(t)
	go func() {
		greeting := make([]byte, 18)
		be.PutUint64(greeting[0:8], nbd.HandshakeMagic)
		be.PutUint16(greeting[16:18], nbd.HandshakeFlagFixedNewstyle)
		server.Write(greeting)
		mustRead(t, server, 4)
		ihave := make([]byte, 8+124)
		be.PutUint64(ihave[0:8], nbd.IHaveOptMagic)
		server.Write(ihave)

		hdr := mustRead(t, server, 16)
		optLen := be.Uint32(hdr[12:16])
		mustRead(t, server, int(optLen))

		msg := "bad export"
		payload := make([]byte, 2+len(msg))
		be.PutUint16(payload[0:2], uint16(len(msg)))
		copy(payload[2:], msg)
		reply := make([]byte, 16+len(payload))
		be.PutUint64(reply[0:8], nbd.OptionReplyMagic)
		be.PutUint32(reply[8:12], nbd.RepErrInvalid)
		be.PutUint32(reply[12:16], uint32(len(payload)))
		copy(reply[16:], payload)
		server.Write(reply)
	}()

	ctx, cancel := testCtx(t)
	defer cancel()
	hs := nbd.NewHandshaker(client)
	if _, err := hs.Greet(ctx); err != nil {
		t.Fatalf("Greet: %v", err)
	}
	_, err := hs.Go(ctx, "missing")
	var optErr *nbd.OptionError
	if !errors.As(err, &optErr) {
		t.Fatalf("expected *OptionError, got %T: %v", err, err)
	}
	if optErr.Reply != nbd.RepErrInvalid || optErr.Message != "bad export" {
		t.Fatalf("option error = %+v", optErr)
	}
}

func TestGreetBadMagic(t *testing.T) {
	client, server := pipePair(t)
	go func() {
		bad := make([]byte, 18)
		server.Write(bad)
	}()
	ctx, cancel := testCtx(t)
	defer cancel()
	hs := nbd.NewHandshaker(client)
	if _, err := hs.Greet(ctx); err == nil {
		t.Fatal("expected magic validation error")
	}
}
