package stomp

import (
	"bytes"
	"io"
	"testing"
	"time"
)

// chunkWriter feeds the decoder through an io.Pipe one byte at a time,
// simulating severe half-packet arrival on a TCP socket.
func TestEndToEndOverByteAtATimePipe(t *testing.T) {
	pr, pw := io.Pipe()
	dec := NewDecoder(pr)

	wire := func(f *Frame) []byte {
		raw, err := Encode(f)
		if err != nil {
			t.Fatalf("encode: %v", err)
		}
		return raw
	}

	session := NewSession()
	var received [][]byte
	session.OnSend = func(_ string, f *Frame) error {
		received = append(received, append([]byte(nil), f.Body...))
		return nil
	}

	frames := []*Frame{
		{
			Command: CmdConnect,
			Header: NewHeader(
				HeaderHost, "edge-gateway",
				HeaderAcceptVersion, "1.2",
			),
		},
		{
			Command: CmdSubscribe,
			Header: NewHeader(
				HeaderID, "sub-1",
				HeaderDestination, "/queue/events",
				HeaderAck, "client",
			),
		},
		// Binary SEND containing NUL octets.
		{
			Command: CmdSend,
			Header:  NewHeader(HeaderDestination, "/queue/events"),
			Body:    []byte{0xde, 0x00, 0xad, 0x00, 0xbe},
		},
		{
			Command: CmdBegin,
			Header:  NewHeader(HeaderTransaction, "tx"),
		},
		{
			Command: CmdDisconnect,
			Header:  NewHeader(HeaderReceipt, "last"),
		},
	}

	go func() {
		for _, f := range frames {
			raw := wire(f)
			for _, b := range raw {
				if _, err := pw.Write([]byte{b}); err != nil {
					return
				}
			}
		}
		// Heartbeats interspersed between frames.
		_, _ = pw.Write([]byte("\n\r\n"))
	}()

	// CONNECT.
	got, err := dec.Read()
	if err != nil {
		t.Fatalf("read connect: %v", err)
	}
	out, err := session.Handle(got)
	if err != nil || out[0].Command != CmdConnected {
		t.Fatalf("connect handling: %v %+v", err, out)
	}

	// SUBSCRIBE.
	got, err = dec.Read()
	if err != nil {
		t.Fatalf("read subscribe: %v", err)
	}
	if _, err := session.Handle(got); err != nil {
		t.Fatalf("subscribe: %v", err)
	}

	// Binary SEND must round-trip byte-for-byte.
	got, err = dec.Read()
	if err != nil {
		t.Fatalf("read binary send: %v", err)
	}
	want := []byte{0xde, 0x00, 0xad, 0x00, 0xbe}
	if !bytes.Equal(got.Body, want) {
		t.Fatalf("binary payload mismatch: %v", got.Body)
	}
	if cl, _ := got.Header.Get(HeaderContentLength); cl != "5" {
		t.Fatalf("content-length should be derived as 5, got %q", cl)
	}
	if _, err := session.Handle(got); err != nil {
		t.Fatalf("send: %v", err)
	}

	// BEGIN.
	got, err = dec.Read()
	if err != nil {
		t.Fatalf("read begin: %v", err)
	}
	if _, err := session.Handle(got); err != nil {
		t.Fatalf("begin: %v", err)
	}

	// Deliver two messages, then buffer a transactional cumulative ACK and
	// abort via DISCONNECT to prove rollback across the streamed boundary.
	msgFrame, err := session.Deliver(&Message{
		SubscriptionID: "sub-1",
		MessageID:      "m-1",
		Destination:    "/queue/events",
		Body:           []byte("one"),
	})
	if err != nil {
		t.Fatalf("deliver one: %v", err)
	}
	ack1, _ := msgFrame.Header.Get(HeaderAck)
	if _, err := session.Deliver(&Message{
		SubscriptionID: "sub-1",
		MessageID:      "m-2",
		Destination:    "/queue/events",
		Body:           []byte("two"),
	}); err != nil {
		t.Fatalf("deliver two: %v", err)
	}

	ackFrame := &Frame{
		Command: CmdAck,
		Header: NewHeader(
			HeaderID, ack1,
			HeaderTransaction, "tx",
		),
	}
	if _, err := session.Handle(ackFrame); err != nil {
		t.Fatalf("transactional ack: %v", err)
	}
	if session.UnackedCount("sub-1") != 2 {
		t.Fatal("buffered ack must not settle early")
	}

	// DISCONNECT arrives; heartbeats after it are simply never read.
	got, err = dec.Read()
	if err != nil {
		t.Fatalf("read disconnect: %v", err)
	}
	out, err = session.Handle(got)
	if err != nil || len(out) != 1 {
		t.Fatalf("disconnect handling: %v %+v", err, out)
	}
	if rid, _ := out[0].Header.Get(HeaderReceiptID); rid != "last" {
		t.Fatalf("disconnect receipt: %q", rid)
	}
	if !session.Closed() || len(session.ActiveTransactions()) != 0 {
		t.Fatal("disconnect must roll back the open transaction")
	}
	if session.UnackedCount("sub-1") != 2 {
		t.Fatalf("uncommitted ACK must be rolled back: %d", session.UnackedCount("sub-1"))
	}

	if !bytes.Equal(received[0], want) {
		t.Fatalf("handler saw corrupted binary body: %v", received[0])
	}

	// Encoder output for a server MESSAGE round-trips through the same codec.
	serverOut, err := Encode(msgFrame)
	if err != nil {
		t.Fatalf("encode message: %v", err)
	}
	roundTrip, err := NewDecoder(bytes.NewReader(serverOut)).Read()
	if err != nil {
		t.Fatalf("decode message: %v", err)
	}
	if roundTrip.Command != CmdMessage || string(roundTrip.Body) != "one" {
		t.Fatalf("message round trip failed: %+v", roundTrip)
	}

	_ = pw.Close()
}

func TestConcurrentSessionAccess(t *testing.T) {
	s := connect12(t)
	subscribe(t, s, "c", "client")

	done := make(chan struct{})
	go func() {
		defer close(done)
		for i := 0; i < 100; i++ {
			_, _ = s.Deliver(&Message{
				SubscriptionID: "c",
				MessageID:      itoa(i),
				Destination:    "/queue/c",
			})
		}
	}()

	deadline := time.After(2 * time.Second)
	for {
		select {
		case <-done:
			return
		case <-deadline:
			t.Fatal("timed out waiting for concurrent delivery")
		}
	}
}
