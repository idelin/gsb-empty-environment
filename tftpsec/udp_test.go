package tftpsec

import (
	"context"
	"errors"
	"net"
	"testing"
	"time"
)

func dialUDP(t *testing.T, server *net.UDPAddr) *net.UDPConn {
	t.Helper()
	c, err := net.DialUDP("udp4", nil, server)
	if err != nil {
		t.Skipf("loopback UDP unavailable: %v", err)
	}
	t.Cleanup(func() { _ = c.Close() })
	return c
}

func readUDPPacket(t *testing.T, c *net.UDPConn, timeout time.Duration) *Packet {
	t.Helper()
	_ = c.SetReadDeadline(time.Now().Add(timeout))
	buf := make([]byte, 65535)
	n, err := c.Read(buf)
	if err != nil {
		var netErr net.Error
		if errors.As(err, &netErr) && netErr.Timeout() {
			return nil
		}
		t.Fatalf("UDP read: %v", err)
	}
	pkt, err := Parse(buf[:n])
	if err != nil {
		t.Fatalf("parse UDP reply: %v", err)
	}
	return pkt
}

func writePacket(t *testing.T, c *net.UDPConn, p *Packet) {
	t.Helper()
	if _, err := c.Write(MustEncode(p)); err != nil {
		t.Fatalf("UDP write: %v", err)
	}
}

// TestUDPLoopbackCrossTIDAndFlood exercises the real ServePacketConn path:
// a second client port receives ERROR code 5 while the legitimate session
// keeps progressing, and a duplicate-ACK flood produces no extra datagrams.
func TestUDPLoopbackCrossTIDAndFlood(t *testing.T) {
	fs := newMemFS()
	fs.addFile("udp-firmware.bin", patternedBytes(2000, 'U'))
	e := newTestEngine(t, fs, testPolicy())

	conn, err := net.ListenUDP("udp4", &net.UDPAddr{IP: net.IPv4(127, 0, 0, 1)})
	if err != nil {
		t.Skipf("listen loopback UDP: %v", err)
	}
	t.Cleanup(func() { _ = conn.Close() })

	ctx, cancel := context.WithCancel(context.Background())
	defer cancel()
	go func() { _ = ServePacketConn(ctx, conn, e) }()

	server := conn.LocalAddr().(*net.UDPAddr)
	alice := dialUDP(t, server)
	attacker := dialUDP(t, server)

	writePacket(t, alice, &Packet{Opcode: OpRRQ, Filename: "udp-firmware.bin", Mode: ModeOctet})
	d1 := readUDPPacket(t, alice, 2*time.Second)
	if d1 == nil || d1.Opcode != OpDATA || d1.Block != 1 {
		t.Fatalf("alice expected DATA1, got %+v", d1)
	}

	// Cross-port ACK from attacker gets ERROR 5.
	writePacket(t, attacker, &Packet{Opcode: OpACK, Block: 1})
	errPkt := readUDPPacket(t, attacker, 2*time.Second)
	if errPkt == nil || errPkt.Opcode != OpERROR || errPkt.ErrCode != ErrCodeUnknownTID {
		t.Fatalf("attacker expected ERROR code 5, got %+v", errPkt)
	}

	// Alice's session continues normally.
	writePacket(t, alice, &Packet{Opcode: OpACK, Block: 1})
	d2 := readUDPPacket(t, alice, 2*time.Second)
	if d2 == nil || d2.Opcode != OpDATA || d2.Block != 2 {
		t.Fatalf("alice expected DATA2 after hijack attempt, got %+v", d2)
	}

	// Dedicated flood client: one legitimate ACK advances to DATA2, then a
	// burst of duplicate ACK1s must be met with silence.
	bob := dialUDP(t, server)
	writePacket(t, bob, &Packet{Opcode: OpRRQ, Filename: "udp-firmware.bin", Mode: ModeOctet})
	b1 := readUDPPacket(t, bob, 2*time.Second)
	if b1 == nil || b1.Opcode != OpDATA {
		t.Fatalf("bob expected DATA1, got %+v", b1)
	}
	writePacket(t, bob, &Packet{Opcode: OpACK, Block: 1})
	b2 := readUDPPacket(t, bob, 2*time.Second)
	if b2 == nil || b2.Opcode != OpDATA || b2.Block != 2 {
		t.Fatalf("bob expected DATA2, got %+v", b2)
	}
	for i := 0; i < 100; i++ {
		writePacket(t, bob, &Packet{Opcode: OpACK, Block: 1})
	}
	if stray := readUDPPacket(t, bob, 400*time.Millisecond); stray != nil {
		t.Fatalf("duplicate ACK flood triggered stray reply: %+v", stray)
	}
	if m := e.Metrics(); m.UnknownTID < 1 || m.DuplicateACKs < 100 {
		t.Fatalf("metrics UnknownTID=%d DuplicateACKs=%d", m.UnknownTID, m.DuplicateACKs)
	}

	cancel()
}

func TestListenAndServeUDPLifecycle(t *testing.T) {
	fs := newMemFS()
	fs.addFile("x.bin", []byte("hello"))
	e := newTestEngine(t, fs, testPolicy())
	ctx, cancel := context.WithCancel(context.Background())
	defer cancel()
	conn, err := ListenAndServeUDP(ctx, "127.0.0.1:0", e)
	if err != nil {
		t.Skipf("ListenAndServeUDP: %v", err)
	}
	t.Cleanup(func() { _ = conn.Close() })

	c := dialUDP(t, conn.LocalAddr().(*net.UDPAddr))
	writePacket(t, c, &Packet{Opcode: OpRRQ, Filename: "x.bin", Mode: ModeOctet})
	pkt := readUDPPacket(t, c, 2*time.Second)
	if pkt == nil || pkt.Opcode != OpDATA || string(pkt.Data) != "hello" {
		t.Fatalf("ListenAndServeUDP read failed: %+v", pkt)
	}
	cancel()
}
