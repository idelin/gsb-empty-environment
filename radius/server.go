package radius

import (
	"context"
	"fmt"
	"net"
)

// ServeUDP runs a sequential RADIUS UDP listener using gateway. It is a
// small integration helper; applications with their own socket loop can
// call Gateway.HandlePacket directly.
//
// Malformed or unauthenticated datagrams are discarded, matching RADIUS
// server behavior. The listener stops when ctx is canceled or the socket
// returns a fatal error.
func ServeUDP(ctx context.Context, listenAddress string, gateway *Gateway) error {
	if gateway == nil {
		return ErrNilGateway
	}
	if ctx == nil {
		ctx = context.Background()
	}

	connection, err := net.ListenPacket("udp", listenAddress)
	if err != nil {
		return fmt.Errorf("radius: listen UDP %q: %w", listenAddress, err)
	}
	defer connection.Close()

	stop := make(chan struct{})
	defer close(stop)
	go func() {
		select {
		case <-ctx.Done():
			_ = connection.Close()
		case <-stop:
		}
	}()

	buffer := make([]byte, MaxPacketLength)
	for {
		n, peer, err := connection.ReadFrom(buffer)
		if err != nil {
			if ctx.Err() != nil {
				return ctx.Err()
			}
			return fmt.Errorf("radius: read UDP: %w", err)
		}

		datagram := append([]byte(nil), buffer[:n]...)
		response, _, err := gateway.HandlePacket(ClientIPFromAddr(peer), datagram)
		if err != nil {
			continue
		}
		if _, err := connection.WriteTo(response, peer); err != nil {
			if ctx.Err() != nil {
				return ctx.Err()
			}
			return fmt.Errorf("radius: write UDP: %w", err)
		}
	}
}
