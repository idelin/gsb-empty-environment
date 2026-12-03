package dnstcp_test

import (
	"context"
	"errors"
	"fmt"
	"net"
	"time"

	"prescreen.local/ps-02f62401d7/dnstcp"
)

// buildExampleQuery is a tiny wire-format A query for example.com.
func buildExampleQuery(id uint16) []byte {
	msg := make([]byte, 12)
	msg[0], msg[1] = byte(id>>8), byte(id)
	msg[4], msg[5] = 0, 1 // QDCOUNT
	msg = append(msg, 7, 'e', 'x', 'a', 'm', 'p', 'l', 'e')
	msg = append(msg, 3, 'c', 'o', 'm', 0)
	msg = append(msg, 0, 1, 0, 1) // QTYPE=A, QCLASS=IN
	return msg
}

func ExampleClient() {
	serverConn, clientConn := net.Pipe()
	defer serverConn.Close()

	// Minimal authoritative side: read one framed query, echo a reply.
	go func() {
		reader := dnstcp.NewFrameReader(serverConn)
		writer := dnstcp.NewFrameWriter(serverConn)
		query, err := reader.ReadFrame()
		if err != nil {
			return
		}
		id, _ := dnstcp.QueryID(query)
		reply := make([]byte, len(query))
		copy(reply, query)
		reply[0], reply[1] = byte(id>>8), byte(id)
		reply[2] = 0x81 // QR=1, RD=1
		_ = writer.WriteFrame(reply)
	}()

	client := dnstcp.New(clientConn, dnstcp.Config{
		QueryTimeout:    time.Second,
		CollisionPolicy: dnstcp.CollisionReject,
		IdleTimeout:     30 * time.Second,
		DrainTimeout:    time.Second,
	})
	defer client.Close()

	reply, err := client.Exchange(context.Background(), buildExampleQuery(0x4242))
	if err != nil {
		fmt.Println("error:", err)
		return
	}
	id, _ := dnstcp.QueryID(reply)
	fmt.Printf("reply id=0x%04x qr=%d\n", id, reply[2]>>7)

	// Graceful half-close with drain, then full teardown.
	if err := client.Shutdown(context.Background()); err != nil && !errors.Is(err, dnstcp.ErrClosed) {
		fmt.Println("shutdown:", err)
	}
	// Output:
	// reply id=0x4242 qr=1
}
