package swim

import (
	"context"
	"encoding/json"
	"fmt"
	"net"
)

// AddressResolver maps a member ID to a UDP address such as "127.0.0.1:9000".
type AddressResolver interface {
	ResolveAddress(id string) (string, bool)
}

// StaticResolver is a simple in-memory ID-to-address map.
type StaticResolver map[string]string

// ResolveAddress implements AddressResolver.
func (r StaticResolver) ResolveAddress(id string) (string, bool) {
	address, ok := r[id]
	return address, ok
}

// UDPTransport is a standard-library JSON-over-UDP carrier for Engine.
//
// Compound SWIM messages are encoded as one JSON datagram. Piggybacked updates
// are part of the same Message, so ping-related traffic remains one packet.
type UDPTransport struct {
	conn     *net.UDPConn
	resolver AddressResolver
}

// NewUDPTransport listens on bindAddress and uses resolver for destination IDs.
// Use "127.0.0.1:0" to let the kernel choose a port and then publish
// LocalAddr().String() through the resolver and membership metadata.
func NewUDPTransport(bindAddress string, resolver AddressResolver) (*UDPTransport, error) {
	address, err := net.ResolveUDPAddr("udp", bindAddress)
	if err != nil {
		return nil, fmt.Errorf("swim: resolve UDP bind address: %w", err)
	}
	conn, err := net.ListenUDP("udp", address)
	if err != nil {
		return nil, fmt.Errorf("swim: listen UDP %s: %w", bindAddress, err)
	}
	if resolver == nil {
		resolver = StaticResolver{}
	}
	return &UDPTransport{conn: conn, resolver: resolver}, nil
}

// LocalAddr returns the bound UDP address.
func (t *UDPTransport) LocalAddr() *net.UDPAddr {
	return t.conn.LocalAddr().(*net.UDPAddr)
}

// Close closes the underlying UDP connection.
func (t *UDPTransport) Close() error {
	return t.conn.Close()
}

// Send implements Transport.
func (t *UDPTransport) Send(msg *Message) error {
	if msg == nil {
		return nil
	}
	addressText, ok := t.resolver.ResolveAddress(msg.To)
	if !ok || addressText == "" {
		return fmt.Errorf("swim: no UDP address for member %q", msg.To)
	}
	address, err := net.ResolveUDPAddr("udp", addressText)
	if err != nil {
		return fmt.Errorf("swim: resolve destination %s: %w", addressText, err)
	}
	payload, err := json.Marshal(msg)
	if err != nil {
		return fmt.Errorf("swim: encode message: %w", err)
	}
	if _, err := t.conn.WriteToUDP(payload, address); err != nil {
		return fmt.Errorf("swim: write UDP message: %w", err)
	}
	return nil
}

// Serve reads UDP datagrams until ctx is cancelled or the connection is closed.
// Decoded messages are handed to engine.Enqueue; the engine's Run loop advances
// the protocol state.
func (t *UDPTransport) Serve(ctx context.Context, engine *Engine) error {
	buffer := make([]byte, 65535)
	for {
		select {
		case <-ctx.Done():
			return ctx.Err()
		default:
		}

		n, _, err := t.conn.ReadFromUDP(buffer)
		if err != nil {
			if ctx.Err() != nil {
				return ctx.Err()
			}
			return fmt.Errorf("swim: read UDP: %w", err)
		}
		var msg Message
		if err := json.Unmarshal(buffer[:n], &msg); err != nil {
			// A malformed datagram must not kill the membership loop.
			continue
		}
		engine.Enqueue(&msg)
	}
}

// ResolveAddress lets an Engine expose its configured member addresses to a
// UDPTransport created with the engine as resolver.
func (e *Engine) ResolveAddress(id string) (string, bool) {
	e.mu.Lock()
	defer e.mu.Unlock()
	member, ok := e.members[id]
	if !ok || member.Addr == "" {
		return "", false
	}
	return member.Addr, true
}
