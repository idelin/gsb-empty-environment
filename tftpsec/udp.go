package tftpsec

import (
	"context"
	"net"
)

// ServePacketConn runs the Engine request loop over an existing UDP
// PacketConn. Each datagram is handed to Engine.Handle and every returned
// datagram is written back to the originating peer. The loop exits when
// ReadFrom returns an error; when ctx is cancelled the connection is closed
// and ServePacketConn returns ctx.Err().
//
// The caller remains responsible for socket options, rate limiting at the
// socket layer and graceful shutdown ordering.
func ServePacketConn(ctx context.Context, conn net.PacketConn, engine *Engine) error {
	buf := make([]byte, 65535)
	stop := make(chan struct{})
	go func() {
		select {
		case <-ctx.Done():
			_ = conn.Close()
		case <-stop:
		}
	}()
	defer close(stop)

	for {
		n, addr, err := conn.ReadFrom(buf)
		if err != nil {
			if ctx.Err() != nil {
				return ctx.Err()
			}
			return err
		}
		raw := make([]byte, n)
		copy(raw, buf[:n])
		peer := PeerFromAddr(addr)
		for _, dg := range engine.Handle(peer, raw) {
			if _, werr := conn.WriteTo(dg, peer.UDPAddr()); werr != nil {
				// A single failed write (e.g. ICMP port unreachable) must not
				// tear down the whole server loop.
				continue
			}
		}
	}
}

// ListenAndServeUDP listens on addr (e.g. ":6969") and serves the engine
// until ctx is cancelled. The returned PacketConn is owned by the caller and
// is closed by the context watcher inside ServePacketConn.
func ListenAndServeUDP(ctx context.Context, addr string, engine *Engine) (net.PacketConn, error) {
	conn, err := net.ListenPacket("udp", addr)
	if err != nil {
		return nil, err
	}
	go func() {
		_ = ServePacketConn(ctx, conn, engine)
	}()
	return conn, nil
}
