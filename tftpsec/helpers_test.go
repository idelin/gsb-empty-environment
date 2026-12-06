package tftpsec

import (
	"bytes"
	"io"
	"net"
	"os"
	"testing"
	"time"
)

// ---- in-memory storage for deterministic engine tests ----

type memReadFile struct {
	data []byte
}

func (f *memReadFile) ReadAt(p []byte, off int64) (int, error) {
	if off < 0 {
		return 0, &os.PathError{Op: "read", Path: "mem", Err: os.ErrInvalid}
	}
	if off >= int64(len(f.data)) {
		return 0, io.EOF
	}
	n := copy(p, f.data[off:])
	if n < len(p) {
		return n, io.EOF
	}
	return n, nil
}

func (f *memReadFile) Close() error { return nil }
func (f *memReadFile) Size() int64  { return int64(len(f.data)) }

type memWriteFile struct {
	buf    bytes.Buffer
	closed bool
}

func (f *memWriteFile) Write(p []byte) (int, error) { return f.buf.Write(p) }
func (f *memWriteFile) Close() error                { f.closed = true; return nil }
func (f *memWriteFile) Bytes() []byte               { return f.buf.Bytes() }

type memFS struct {
	root          string
	files         map[string][]byte
	writes        map[string]*memWriteFile
	openReadCalls []string
}

func newMemFS() *memFS {
	return &memFS{
		root:   "/srv/tftp",
		files:  map[string][]byte{},
		writes: map[string]*memWriteFile{},
	}
}

func (m *memFS) addFile(name string, data []byte) { m.files[name] = data }

func (m *memFS) ResolveName(name string) (string, error) {
	return ResolvePath(m.root, name)
}

func (m *memFS) OpenRead(name string) (ReadFile, error) {
	full, err := m.ResolveName(name)
	if err != nil {
		return nil, err
	}
	rel, err := RelativeName(m.root, full)
	if err != nil {
		return nil, err
	}
	m.openReadCalls = append(m.openReadCalls, rel)
	data, ok := m.files[rel]
	if !ok {
		return nil, &os.PathError{Op: "open", Path: rel, Err: os.ErrNotExist}
	}
	return &memReadFile{data: data}, nil
}

func (m *memFS) OpenWrite(name string, _ int64) (WriteFile, error) {
	full, err := m.ResolveName(name)
	if err != nil {
		return nil, err
	}
	rel, err := RelativeName(m.root, full)
	if err != nil {
		return nil, err
	}
	w := &memWriteFile{}
	m.writes[rel] = w
	return w, nil
}

func (m *memFS) writtenBytes(name string) []byte {
	if w, ok := m.writes[name]; ok {
		return w.Bytes()
	}
	return nil
}

// ---- test helpers ----

func testPolicy() Policy {
	p := DefaultPolicy()
	p.MaxBlkSize = HardMaxBlkSize
	p.MaxWindowSize = 64
	p.MaxWindowBytes = 1 << 20
	p.MaxWriteBytes = 1 << 20
	p.MaxAmplifyRatio = 1_000_000
	p.IdleTimeout = time.Minute
	return p
}

func newTestEngine(t *testing.T, fs FileSystem, pol Policy) *Engine {
	t.Helper()
	e, err := NewEngine(Config{Policy: pol, FS: fs})
	if err != nil {
		t.Fatalf("NewEngine: %v", err)
	}
	t.Cleanup(func() { _ = e.Close() })
	return e
}

func testPeer(ip string, port int) Peer {
	return Peer{IP: net.ParseIP(ip), Port: port}
}

func handlePacket(t *testing.T, e *Engine, p Peer, pkt *Packet) []*Packet {
	t.Helper()
	return handleRaw(t, e, p, MustEncode(pkt))
}

func handleRaw(t *testing.T, e *Engine, p Peer, raw []byte) []*Packet {
	t.Helper()
	dgs := e.Handle(p, raw)
	out := make([]*Packet, 0, len(dgs))
	for _, dg := range dgs {
		parsed, err := Parse(dg)
		if err != nil {
			t.Fatalf("Parse engine reply %x: %v", dg, err)
		}
		out = append(out, parsed)
	}
	return out
}

func requireErrorReply(t *testing.T, replies []*Packet, code uint16) *Packet {
	t.Helper()
	if len(replies) != 1 {
		t.Fatalf("expected exactly 1 reply, got %d: %+v", len(replies), replies)
	}
	if replies[0].Opcode != OpERROR {
		t.Fatalf("expected ERROR reply, got %s (%+v)", OpcodeName(replies[0].Opcode), replies[0])
	}
	if replies[0].ErrCode != code {
		t.Fatalf("ERROR code = %d, want %d (message=%q)", replies[0].ErrCode, code, replies[0].ErrMessage)
	}
	return replies[0]
}

func requireDataReply(t *testing.T, replies []*Packet) *Packet {
	t.Helper()
	if len(replies) != 1 {
		t.Fatalf("expected exactly 1 reply, got %d: %+v", len(replies), replies)
	}
	if replies[0].Opcode != OpDATA {
		t.Fatalf("expected DATA reply, got %s (%+v)", OpcodeName(replies[0].Opcode), replies[0])
	}
	return replies[0]
}

func optionMap(pkt *Packet) map[string]string {
	m := make(map[string]string, len(pkt.Options))
	for _, opt := range pkt.Options {
		m[toLowerASCII(opt.Key)] = opt.Value
	}
	return m
}

func toLowerASCII(s string) string {
	b := []byte(s)
	for i := range b {
		if b[i] >= 'A' && b[i] <= 'Z' {
			b[i] += 'a' - 'A'
		}
	}
	return string(b)
}

func patternedBytes(n int, seed byte) []byte {
	b := make([]byte, n)
	for i := range b {
		b[i] = seed + byte(i%251)
	}
	return b
}
