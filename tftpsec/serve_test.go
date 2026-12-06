package tftpsec

import (
	"context"
	"errors"
	"net"
	"sync"
	"testing"
	"time"
)

// fakePacketConn is an in-memory net.PacketConn that lets the ServePacketConn
// loop be tested without OS UDP sockets (sandboxes may forbid bind).
type fakePacketConn struct {
	mu       sync.Mutex
	incoming chan fakeDatagram
	outgoing []fakeDatagram
	closed   bool
	local    net.Addr
}

type fakeDatagram struct {
	data []byte
	addr net.Addr
}

func newFakePacketConn() *fakePacketConn {
	return &fakePacketConn{
		incoming: make(chan fakeDatagram, 128),
		local:    &net.UDPAddr{IP: net.IPv4(127, 0, 0, 1), Port: 69},
	}
}

func (c *fakePacketConn) ReadFrom(p []byte) (int, net.Addr, error) {
	dg, ok := <-c.incoming
	if !ok {
		return 0, nil, net.ErrClosed
	}
	n := copy(p, dg.data)
	return n, dg.addr, nil
}

func (c *fakePacketConn) WriteTo(p []byte, addr net.Addr) (int, error) {
	c.mu.Lock()
	defer c.mu.Unlock()
	c.outgoing = append(c.outgoing, fakeDatagram{data: append([]byte(nil), p...), addr: addr})
	return len(p), nil
}

func (c *fakePacketConn) Close() error {
	c.mu.Lock()
	defer c.mu.Unlock()
	if !c.closed {
		c.closed = true
		close(c.incoming)
	}
	return nil
}

func (c *fakePacketConn) LocalAddr() net.Addr              { return c.local }
func (c *fakePacketConn) SetDeadline(time.Time) error      { return nil }
func (c *fakePacketConn) SetReadDeadline(time.Time) error  { return nil }
func (c *fakePacketConn) SetWriteDeadline(time.Time) error { return nil }

func (c *fakePacketConn) snapshotOutgoing() []fakeDatagram {
	c.mu.Lock()
	defer c.mu.Unlock()
	out := make([]fakeDatagram, len(c.outgoing))
	copy(out, c.outgoing)
	return out
}

func waitUntil(t *testing.T, timeout time.Duration, cond func() bool) {
	t.Helper()
	deadline := time.Now().Add(timeout)
	for time.Now().Before(deadline) {
		if cond() {
			return
		}
		time.Sleep(2 * time.Millisecond)
	}
	t.Fatal("condition not reached before timeout")
}

// TestServePacketConnInMemory drives the real Serve loop over a fake
// PacketConn: request/reply addressing, cross-TID ERROR routing and duplicate
// ACK suppression all flow through ServePacketConn.
func TestServePacketConnInMemory(t *testing.T) {
	fs := newMemFS()
	fs.addFile("serve.bin", patternedBytes(2000, 'S'))
	e := newTestEngine(t, fs, testPolicy())
	conn := newFakePacketConn()

	ctx, cancel := context.WithCancel(context.Background())
	defer cancel()
	serveDone := make(chan error, 1)
	go func() { serveDone <- ServePacketConn(ctx, conn, e) }()

	clientAddr := &net.UDPAddr{IP: net.ParseIP("127.0.0.1"), Port: 41001}
	attackerAddr := &net.UDPAddr{IP: net.ParseIP("127.0.0.1"), Port: 41002}

	send := func(addr net.Addr, pkt *Packet) {
		conn.incoming <- fakeDatagram{data: MustEncode(pkt), addr: addr}
	}

	send(clientAddr, &Packet{Opcode: OpRRQ, Filename: "serve.bin", Mode: ModeOctet})
	waitUntil(t, 2*time.Second, func() bool { return len(conn.snapshotOutgoing()) >= 1 })

	send(clientAddr, &Packet{Opcode: OpACK, Block: 1})
	waitUntil(t, 2*time.Second, func() bool { return len(conn.snapshotOutgoing()) >= 2 })

	send(attackerAddr, &Packet{Opcode: OpACK, Block: 1})
	waitUntil(t, 2*time.Second, func() bool { return len(conn.snapshotOutgoing()) >= 3 })

	for i := 0; i < 50; i++ {
		send(clientAddr, &Packet{Opcode: OpACK, Block: 1})
	}
	waitUntil(t, 2*time.Second, func() bool { return e.Metrics().DuplicateACKs >= 50 })
	time.Sleep(50 * time.Millisecond)

	out := conn.snapshotOutgoing()
	if len(out) != 3 {
		t.Fatalf("Serve emitted %d datagrams, want 3 (duplicate flood must be silent)", len(out))
	}

	p0, err := Parse(out[0].data)
	if err != nil || p0.Opcode != OpDATA || p0.Block != 1 {
		t.Fatalf("out[0] = %+v err=%v", p0, err)
	}
	if out[0].addr.String() != clientAddr.String() {
		t.Errorf("DATA1 addressed to %s, want %s", out[0].addr, clientAddr)
	}

	p1, err := Parse(out[1].data)
	if err != nil || p1.Opcode != OpDATA || p1.Block != 2 {
		t.Fatalf("out[1] = %+v err=%v", p1, err)
	}
	if out[1].addr.String() != clientAddr.String() {
		t.Errorf("DATA2 addressed to %s, want %s", out[1].addr, clientAddr)
	}

	p2, err := Parse(out[2].data)
	if err != nil || p2.Opcode != OpERROR || p2.ErrCode != ErrCodeUnknownTID {
		t.Fatalf("out[2] = %+v err=%v", p2, err)
	}
	if out[2].addr.String() != attackerAddr.String() {
		t.Errorf("ERROR5 addressed to %s, want %s", out[2].addr, attackerAddr)
	}

	cancel()
	select {
	case err := <-serveDone:
		if !errors.Is(err, context.Canceled) {
			t.Fatalf("Serve exit error = %v, want context.Canceled", err)
		}
	case <-time.After(2 * time.Second):
		t.Fatal("ServePacketConn did not stop after cancel")
	}
}
