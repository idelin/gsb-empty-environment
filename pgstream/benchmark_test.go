package pgstream_test

import (
	"fmt"
	"testing"

	"formal.local/w10b3-388952ed9e/pgstream"
)

func buildBenchmarkRowStream(rows int) []byte {
	description := messageFrame(pgstream.MsgRowDescription, concat(
		putU16(1),
		cstring("id"), putU32(0), putI16(0), putU32(23), putI16(4), putI32(-1), putI16(0),
	))
	data := make([]byte, 0, len(description)+rows*15)
	data = append(data, description...)
	rowPrefix := concat(putU16(1), putI32(4))
	for i := 0; i < rows; i++ {
		rowPayload := append(append([]byte(nil), rowPrefix...), putU32(uint32(i))...)
		data = append(data, messageFrame(pgstream.MsgDataRow, rowPayload)...)
	}
	return data
}

func benchmarkRowParse(b *testing.B, data []byte, chunkSize int) {
	b.Helper()
	var checksum uint64
	handler := func(event pgstream.Event) error {
		if event.Kind == pgstream.EventRow {
			row := event.Row
			checksum += uint64(len(row.Columns))
			if len(row.Columns) == 1 && len(row.Columns[0].Value) == 4 {
				checksum += uint64(row.Columns[0].Value[3])
			}
		}
		return nil
	}

	b.SetBytes(int64(len(data)))
	b.ResetTimer()
	for iteration := 0; iteration < b.N; iteration++ {
		parser := pgstream.NewParser(handler, pgstream.WithDirection(pgstream.DirectionServer))
		for start := 0; start < len(data); start += chunkSize {
			end := start + chunkSize
			if end > len(data) {
				end = len(data)
			}
			if err := parser.Feed(data[start:end]); err != nil {
				b.Fatalf("Feed at %d: %v", start, err)
			}
		}
		if err := parser.Finish(); err != nil {
			b.Fatal(err)
		}
	}
	b.StopTimer()
	if checksum == 0 {
		b.Fatal("handler did not observe rows")
	}
}

func BenchmarkDataRowThroughput(b *testing.B) {
	if testing.Short() {
		b.Skip("short mode skips throughput fixture")
	}
	data := buildBenchmarkRowStream(4_000_000)
	b.Logf("fixture size %.2f MiB", float64(len(data))/1024/1024)
	for _, chunkSize := range []int{512, 4 << 10, 64 << 10} {
		b.Run(fmt.Sprintf("chunk-%d", chunkSize), func(b *testing.B) {
			benchmarkRowParse(b, data, chunkSize)
		})
	}
}

func BenchmarkCopyDataThroughput(b *testing.B) {
	const blockSize = 32 << 10
	block := make([]byte, blockSize)
	for i := range block {
		block[i] = byte(i)
	}
	response := messageFrame(pgstream.MsgCopyOutResponse, concat([]byte{0}, putU16(1), putI16(0)))
	done := messageFrame(pgstream.MsgCopyDone, nil)
	complete := messageFrame(pgstream.MsgCommandComplete, cstring("COPY 1"))
	ready := messageFrame(pgstream.MsgReadyForQuery, []byte{'I'})

	const blocks = 4096 // 128 MiB of copy payload
	data := make([]byte, 0, len(response)+blocks*(blockSize+5)+len(done)+len(complete)+len(ready))
	data = append(data, response...)
	frame := messageFrame(pgstream.MsgCopyData, block)
	for i := 0; i < blocks; i++ {
		data = append(data, frame...)
	}
	data = append(data, done...)
	data = append(data, complete...)
	data = append(data, ready...)

	observed := 0
	handler := func(event pgstream.Event) error {
		if event.Message != nil && event.Message.CopyData != nil {
			observed++
		}
		return nil
	}
	b.SetBytes(int64(len(data)))
	b.ResetTimer()
	for i := 0; i < b.N; i++ {
		if err := pgstream.ParseBytes(data, handler, pgstream.WithDirection(pgstream.DirectionServer)); err != nil {
			b.Fatal(err)
		}
	}
	b.StopTimer()
	if observed != blocks {
		b.Fatal("copy data not observed")
	}
}
