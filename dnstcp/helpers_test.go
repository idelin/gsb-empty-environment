package dnstcp

import (
	"encoding/binary"
	"net"
	"testing"
	"time"
)

func encodeName(name string) []byte {
	var out []byte
	label := make([]byte, 0, len(name))
	flush := func() {
		out = append(out, byte(len(label)))
		out = append(out, label...)
		label = label[:0]
	}
	for i := 0; i < len(name); i++ {
		if name[i] == '.' {
			flush()
			continue
		}
		label = append(label, name[i])
	}
	out = append(out, 0)
	return out
}

// buildQuery constructs a minimal standard query: header + one question.
func buildQuery(id uint16, qname string, qtype uint16) []byte {
	msg := make([]byte, 12)
	binary.BigEndian.PutUint16(msg[0:2], id)
	binary.BigEndian.PutUint16(msg[4:6], 1) // QDCOUNT
	msg = append(msg, encodeName(qname)...)
	msg = append(msg, byte(qtype>>8), byte(qtype), 0x00, 0x01)
	return msg
}

// buildReply mirrors the query question and stores rcode in the low header
// bits so tests can distinguish distinct responses.
func buildReply(id uint16, qname string, qtype uint16, rcode byte) []byte {
	msg := make([]byte, 12)
	binary.BigEndian.PutUint16(msg[0:2], id)
	msg[2] = 0x81 // QR=1, RD=1
	msg[3] = rcode
	binary.BigEndian.PutUint16(msg[4:6], 1)
	msg = append(msg, encodeName(qname)...)
	msg = append(msg, byte(qtype>>8), byte(qtype), 0x00, 0x01)
	return msg
}

// setMarker/storeMarker write a per-caller tag into the reply's QCLASS low
// byte (a field this gateway never inspects) so tests can assert that a
// reordered response still reaches exactly its originating caller.
func setMarker(msg []byte, marker byte) []byte {
	msg[len(msg)-1] = marker
	return msg
}

func markerOf(msg []byte) byte { return msg[len(msg)-1] }

// byteAtATimeConn wraps the server side so every Write hits the wire one
// byte per syscall, exercising the client's half-packet reassembly.
type byteAtATimeConn struct {
	net.Conn
	delay time.Duration
}

func (c *byteAtATimeConn) Write(p []byte) (int, error) {
	for i := 0; i < len(p); i++ {
		if _, err := c.Conn.Write(p[i : i+1]); err != nil {
			return i, err
		}
		if c.delay > 0 {
			time.Sleep(c.delay)
		}
	}
	return len(p), nil
}

type testServer struct {
	serverConn net.Conn
	clientConn net.Conn
	fr         *FrameReader
	fw         *FrameWriter
}

func startTestServerAsync(t *testing.T) *testServer {
	t.Helper()
	serverConn, clientConn := bufferedPipe()
	return &testServer{
		serverConn: serverConn,
		clientConn: clientConn,
		fr:         NewFrameReader(serverConn),
		fw:         NewFrameWriter(serverConn),
	}
}

func (s *testServer) readQuery() ([]byte, error) {
	return s.fr.ReadFrame()
}

func (s *testServer) write(msg []byte) error {
	return s.fw.WriteFrame(msg)
}

func (s *testServer) client(t *testing.T, cfg Config) *Client {
	t.Helper()
	return New(s.clientConn, cfg)
}

func (s *testServer) close() {
	_ = s.serverConn.Close()
	_ = s.clientConn.Close()
}

// enableByteAtATimeWrites forces every server response byte into a
// separate Write, driving the client's half-packet reassembly path.
func (s *testServer) enableByteAtATimeWrites(delay time.Duration) {
	slow := &byteAtATimeConn{Conn: s.serverConn, delay: delay}
	s.fw = NewFrameWriter(slow)
}

func (s *testServer) rawConn() net.Conn { return s.serverConn }

func waitForInFlight(t *testing.T, c *Client, want int) {
	t.Helper()
	deadline := time.Now().Add(2 * time.Second)
	for time.Now().Before(deadline) {
		if c.Stats().InFlight == want {
			return
		}
		time.Sleep(time.Millisecond)
	}
	t.Fatalf("InFlight never reached %d, stats=%+v", want, c.Stats())
}

func appendU32(buf []byte, v uint32) []byte {
	return append(buf, byte(v>>24), byte(v>>16), byte(v>>8), byte(v))
}
