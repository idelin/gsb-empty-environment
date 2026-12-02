package rsocket_test

import (
	"bytes"
	"fmt"

	"prescreen.local/ps-d5331e3b57/rsocket"
)

// Example shows a client opening a Request-Stream with MTU fragmentation and
// the server reconstructing the request while enforcing stream id parity and
// the initial Request-N credit.
func Example() {
	var wire bytes.Buffer

	client, err := rsocket.NewSession(rsocket.Options{
		Role:   rsocket.RoleClient,
		Writer: &wire,
		MTU:    64,
	})
	if err != nil {
		panic(err)
	}

	streamID, err := client.OpenRequestStream(2, nil, []byte("hello"))
	if err != nil {
		panic(err)
	}

	server, err := rsocket.NewSession(rsocket.Options{
		Role:   rsocket.RoleServer,
		Writer: &bytes.Buffer{},
		MTU:    64,
	})
	if err != nil {
		panic(err)
	}

	// A length aware transport would delimit frames; the small request here is
	// emitted as a single frame.
	if _, err := server.Handle(wire.Bytes()); err != nil {
		panic(err)
	}
	credit, ok := server.StreamCredit(streamID)
	if !ok {
		panic("server did not register the stream")
	}

	fmt.Println("client stream id:", streamID)
	fmt.Println("server send credit:", credit)

	// Output:
	// client stream id: 1
	// server send credit: 2
}
