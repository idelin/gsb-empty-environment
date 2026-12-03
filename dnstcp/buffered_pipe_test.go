package dnstcp

import (
	"bytes"
	"io"
	"net"
	"sync"
	"time"
)

// bufferedPipe returns an in-memory connected pair whose writes go through
// bounded buffers, mimicking TCP socket buffering: a Write returns once the
// bytes are buffered instead of rendezvousing with a matching Read.
func bufferedPipe() (net.Conn, net.Conn) {
	a2b := newPipeBuffer()
	b2a := newPipeBuffer()
	a := &bufferedConn{name: "a", rd: b2a, wr: a2b}
	b := &bufferedConn{name: "b", rd: a2b, wr: b2a}
	a.peer, b.peer = b, a
	return a, b
}

type pipeBuffer struct {
	mu     sync.Mutex
	cond   *sync.Cond
	buf    bytes.Buffer
	closed bool
}

func newPipeBuffer() *pipeBuffer {
	pb := &pipeBuffer{}
	pb.cond = sync.NewCond(&pb.mu)
	return pb
}

func (pb *pipeBuffer) write(p []byte) (int, error) {
	pb.mu.Lock()
	defer pb.mu.Unlock()
	if pb.closed {
		return 0, io.ErrClosedPipe
	}
	n, err := pb.buf.Write(p)
	pb.cond.Broadcast()
	return n, err
}

func (pb *pipeBuffer) read(p []byte) (int, error) {
	pb.mu.Lock()
	defer pb.mu.Unlock()
	for pb.buf.Len() == 0 {
		if pb.closed {
			return 0, io.EOF
		}
		pb.cond.Wait()
	}
	n, err := pb.buf.Read(p)
	if pb.closed && pb.buf.Len() == 0 {
		err = io.EOF
	}
	return n, err
}

func (pb *pipeBuffer) close() {
	pb.mu.Lock()
	pb.closed = true
	pb.cond.Broadcast()
	pb.mu.Unlock()
}

type bufferedConn struct {
	name      string
	rd        *pipeBuffer
	wr        *pipeBuffer
	peer      *bufferedConn
	closedMu  sync.Mutex
	closed    bool
	deadlineM sync.Mutex
	readDL    time.Time
	writeDL   time.Time
}

func (c *bufferedConn) Read(p []byte) (int, error) {
	if c.isClosed() {
		return 0, io.ErrClosedPipe
	}
	type result struct {
		n   int
		err error
	}
	ch := make(chan result, 1)
	go func() {
		n, err := c.rd.read(p)
		ch <- result{n, err}
	}()
	c.deadlineM.Lock()
	dl := c.readDL
	c.deadlineM.Unlock()
	var timer <-chan time.Time
	if !dl.IsZero() {
		if d := time.Until(dl); d > 0 {
			timer = time.After(d)
		} else {
			return 0, errDeadline
		}
	}
	select {
	case r := <-ch:
		return r.n, r.err
	case <-timer:
		return 0, errDeadline
	}
}

func (c *bufferedConn) Write(p []byte) (int, error) {
	if c.isClosed() {
		return 0, io.ErrClosedPipe
	}
	type result struct {
		n   int
		err error
	}
	ch := make(chan result, 1)
	go func() {
		n, err := c.wr.write(p)
		ch <- result{n, err}
	}()
	c.deadlineM.Lock()
	dl := c.writeDL
	c.deadlineM.Unlock()
	var timer <-chan time.Time
	if !dl.IsZero() {
		if d := time.Until(dl); d > 0 {
			timer = time.After(d)
		} else {
			return 0, errDeadline
		}
	}
	select {
	case r := <-ch:
		return r.n, r.err
	case <-timer:
		return 0, errDeadline
	}
}

func (c *bufferedConn) Close() error {
	c.closedMu.Lock()
	if c.closed {
		c.closedMu.Unlock()
		return nil
	}
	c.closed = true
	c.closedMu.Unlock()
	c.rd.close()
	c.wr.close()
	return nil
}

// CloseWrite half-closes the sending direction, like TCPConn.CloseWrite.
func (c *bufferedConn) CloseWrite() error {
	c.wr.close()
	return nil
}

func (c *bufferedConn) isClosed() bool {
	c.closedMu.Lock()
	defer c.closedMu.Unlock()
	return c.closed
}

func (c *bufferedConn) LocalAddr() net.Addr                { return pipeAddr(c.name) }
func (c *bufferedConn) RemoteAddr() net.Addr               { return pipeAddr(c.peer.name) }
func (c *bufferedConn) SetDeadline(t time.Time) error      { c.readDL = t; c.writeDL = t; return nil }
func (c *bufferedConn) SetReadDeadline(t time.Time) error  { c.readDL = t; return nil }
func (c *bufferedConn) SetWriteDeadline(t time.Time) error { c.writeDL = t; return nil }

type pipeAddr string

func (a pipeAddr) Network() string { return "pipe" }
func (a pipeAddr) String() string  { return string(a) }

var errDeadline = &netError{msg: "i/o timeout", timeout: true}

type netError struct {
	msg     string
	timeout bool
}

func (e *netError) Error() string   { return e.msg }
func (e *netError) Timeout() bool   { return e.timeout }
func (e *netError) Temporary() bool { return false }
