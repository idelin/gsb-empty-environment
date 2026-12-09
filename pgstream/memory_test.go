package pgstream_test

import (
	"bytes"
	"io"
	"os"
	"runtime"
	"strconv"
	"syscall"
	"testing"

	"formal.local/w10b3-388952ed9e/pgstream"
)

type generatedRowReader struct {
	rows    int64
	next    int64
	current []byte
	pos     int
}

func (r *generatedRowReader) Read(p []byte) (int, error) {
	if len(p) == 0 {
		return 0, nil
	}
	total := 0
	for len(p) > 0 {
		if r.current == nil || r.pos >= len(r.current) {
			if r.next >= r.rows {
				if total > 0 {
					return total, nil
				}
				return 0, io.EOF
			}
			payload := concat(putU16(1), putI32(4), putU32(uint32(r.next)))
			r.current = messageFrame(pgstream.MsgDataRow, payload)
			r.pos = 0
			r.next++
		}
		copied := copy(p, r.current[r.pos:])
		r.pos += copied
		p = p[copied:]
		total += copied
	}
	return total, nil
}

func benchmarkRowDescription() []byte {
	return messageFrame(pgstream.MsgRowDescription, concat(
		putU16(1),
		cstring("id"), putU32(0), putI16(0), putU32(23), putI16(4), putI32(-1), putI16(0),
	))
}

func TestLargeStreamMemoryBound(t *testing.T) {
	rows := int64(200_000)
	if value := os.Getenv("PGSTREAM_MEMORY_ROWS"); value != "" {
		parsed, err := strconv.ParseInt(value, 10, 64)
		if err != nil {
			t.Fatalf("invalid PGSTREAM_MEMORY_ROWS %q: %v", value, err)
		}
		rows = parsed
	}

	source := io.MultiReader(bytes.NewReader(benchmarkRowDescription()), &generatedRowReader{rows: rows})
	seenRows := int64(0)
	parser := pgstream.NewParser(func(event pgstream.Event) error {
		if event.Kind == pgstream.EventRow {
			seenRows++
		}
		return nil
	}, pgstream.WithDirection(pgstream.DirectionServer))

	scratch := make([]byte, pgstream.DefaultReadBufferSize)
	for {
		n, err := source.Read(scratch)
		if n > 0 {
			if feedErr := parser.Feed(scratch[:n]); feedErr != nil {
				t.Fatalf("Feed: %v", feedErr)
			}
		}
		if err == io.EOF {
			break
		}
		if err != nil {
			t.Fatalf("Read: %v", err)
		}
	}
	if err := parser.Finish(); err != nil {
		t.Fatalf("Finish: %v", err)
	}
	if seenRows != rows {
		t.Fatalf("seen rows = %d, want %d", seenRows, rows)
	}

	runtime.GC()
	var stats runtime.MemStats
	runtime.ReadMemStats(&stats)
	var usage syscall.Rusage
	if err := syscall.Getrusage(syscall.RUSAGE_SELF, &usage); err == nil {
		t.Logf("getrusage ru_maxrss=%d (Darwin bytes; Linux KiB)", usage.Maxrss)
	}
	t.Logf("stream rows=%d (~%.2f MiB wire); HeapAlloc=%.2f MiB HeapSys=%.2f MiB Sys=%.2f MiB",
		rows, float64(rows*15)/1024/1024,
		float64(stats.HeapAlloc)/1024/1024,
		float64(stats.HeapSys)/1024/1024,
		float64(stats.Sys)/1024/1024)
	if stats.HeapAlloc > 64<<20 {
		t.Fatalf("live heap %.2f MiB exceeds 64 MiB", float64(stats.HeapAlloc)/1024/1024)
	}
}
