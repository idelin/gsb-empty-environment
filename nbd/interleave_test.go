package nbd_test

import (
	"bytes"
	"sync"
	"testing"

	"prescreen.local/ps-8f72e509ee/nbd"
)

func pattern(n int, base byte) []byte {
	buf := make([]byte, n)
	for i := range buf {
		buf[i] = base + byte(i%7)
	}
	return buf
}

// TestInterleavedStructuredRead issues several concurrent reads whose
// fragments are deliberately shuffled across cookies and delivered out of
// order, proving the demultiplexer maps every fragment to the right buffer
// without any byte misplacement.
func TestInterleavedStructuredRead(t *testing.T) {
	client, server := pipePair(t)
	conn := nbd.NewConn(client, true)
	defer conn.Close()

	type job struct {
		offset uint64
		length uint32
		base   byte
	}
	jobs := []job{
		{0, 63, 0xA0},
		{128, 96, 0xB1},
		{1024, 30, 0xC2},
		{4096, 129, 0xD3},
	}

	type frag struct {
		cookie uint64
		rel    uint64
		data   []byte
		hole   bool
	}
	fragments := make([]frag, 0, len(jobs)*3)

	type readResult struct {
		buf []byte
		err error
	}
	results := make([]readResult, len(jobs))

	var wg sync.WaitGroup
	for i, j := range jobs {
		wg.Add(1)
		go func(i int, j job) {
			defer wg.Done()
			buf := make([]byte, j.length)
			ctx, cancel := testCtx(t)
			defer cancel()
			err := conn.ReadAt(ctx, buf, j.offset)
			results[i] = readResult{buf: buf, err: err}
		}(i, j)
	}

	// Server collects every request before answering so the fragment streams
	// can be fully interleaved.
	cookieByOffset := make(map[uint64]uint64)
	for i := range jobs {
		_, cmd, cookie, offset, length, _ := readRequest(t, server)
		if cmd != nbd.CmdRead {
			t.Fatalf("request %d: cmd = %d", i, cmd)
		}
		var job *job
		for j := range jobs {
			if jobs[j].offset == offset && jobs[j].length == length {
				job = &jobs[j]
				break
			}
		}
		if job == nil {
			t.Fatalf("unexpected request offset %d length %d", offset, length)
		}
		cookieByOffset[offset] = cookie

		want := pattern(int(length), job.base)
		third := len(want) / 3
		fragments = append(fragments,
			frag{cookie: cookie, rel: 0, data: append([]byte(nil), want[:third]...)},
			frag{cookie: cookie, rel: uint64(third), data: make([]byte, third), hole: true},
			frag{cookie: cookie, rel: uint64(2 * third), data: append([]byte(nil), want[2*third:]...)},
		)
	}

	// Emit every fragment in reverse order: later cookies first, and inside a
	// request the high-offset fragment precedes the low-offset one.
	for i := len(fragments) - 1; i >= 0; i-- {
		f := fragments[i]
		if f.hole {
			if err := writeOffsetHole(server, f.cookie, f.rel, uint64(len(f.data))); err != nil {
				t.Fatalf("write hole fragment: %v", err)
			}
		} else {
			if err := writeOffsetData(server, f.cookie, f.rel, f.data); err != nil {
				t.Fatalf("write data fragment: %v", err)
			}
		}
	}
	for _, cookie := range cookieByOffset {
		if err := writeDone(server, cookie); err != nil {
			t.Fatalf("write done: %v", err)
		}
	}

	wg.Wait()
	for i, j := range jobs {
		if results[i].err != nil {
			t.Fatalf("read %d: %v", i, results[i].err)
		}
		want := pattern(int(j.length), j.base)
		third := len(want) / 3
		for k := third; k < 2*third; k++ {
			want[k] = 0
		}
		if !bytes.Equal(results[i].buf, want) {
			t.Fatalf("read %d buffer mismatch (data misplacement)\n got: %x\nwant: %x", i, results[i].buf, want)
		}
	}
}

// TestUnknownCookieRejected makes a cookie mapping error fatal instead of
// silently routing bytes into another request's buffer.
func TestUnknownCookieRejected(t *testing.T) {
	client, server := pipePair(t)
	conn := nbd.NewConn(client, true)
	defer conn.Close()

	errCh := make(chan error, 1)
	go func() {
		ctx, cancel := testCtx(t)
		defer cancel()
		buf := make([]byte, 32)
		errCh <- conn.ReadAt(ctx, buf, 0)
	}()

	_, _, cookie, _, _, _, err := serverReadRequest(server)
	if err != nil {
		t.Fatalf("server read: %v", err)
	}
	if err := writeOffsetData(server, cookie+999, 0, make([]byte, 8)); err != nil {
		t.Fatalf("write unknown-cookie fragment: %v", err)
	}

	readErr := <-errCh
	if readErr == nil {
		t.Fatal("expected error for unknown cookie")
	}
}
