package msrp_test

import (
	"bytes"
	"errors"
	"fmt"
	"io"

	"formal.local/w03-d628e1f146/msrp"
)

// Example shows the recommended end-to-end usage: register the authenticated
// session pair, decode a chunked MSRP stream and reassemble the message.
func Example() {
	var stream bytes.Buffer
	writeFrame := func(tid, messageID, byteRange string, body []byte, flag byte) {
		fmt.Fprintf(&stream, "MSRP %s SEND\r\n", tid)
		fmt.Fprintf(&stream, "To-Path: msrp://gw.example/bob-session;tcp\r\n")
		fmt.Fprintf(&stream, "From-Path: msrp://client.example/alice-session;tcp\r\n")
		fmt.Fprintf(&stream, "Message-ID: %s\r\n", messageID)
		fmt.Fprintf(&stream, "Byte-Range: %s\r\n", byteRange)
		fmt.Fprintf(&stream, "\r\n")
		stream.Write(body)
		fmt.Fprintf(&stream, "-------%s%c\r\n", tid, flag)
	}

	writeFrame("tx-1", "msg-1", "1-5/10", []byte("hello"), msrp.FlagMore)
	writeFrame("tx-2", "msg-1", "6-10/10", []byte(" RCS!"), msrp.FlagComplete)

	registry := msrp.NewSessionRegistry()
	_ = registry.BindPair("conn-1", []string{"alice-session"}, []string{"bob-session"})
	reassembler := msrp.NewReassembler(msrp.DefaultConfig())
	reassembler.SetRegistry(registry)

	decoder := msrp.NewDecoder(&stream, msrp.DefaultOptions())
	for {
		frame, err := decoder.Next()
		if errors.Is(err, io.EOF) {
			break
		}
		if err != nil {
			panic(err)
		}
		message, err := reassembler.Accept("conn-1", frame)
		if err != nil {
			panic(err)
		}
		if message != nil {
			fmt.Printf("message=%q chunks=%d\n", message.Data, message.ChunkCount)
		}
	}

	// Output:
	// message="hello RCS!" chunks=2
}
