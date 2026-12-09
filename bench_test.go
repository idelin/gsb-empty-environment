package kdl

import (
	"bytes"
	"fmt"
	"strings"
	"testing"
)

func benchmarkDocument(nodes int) []byte {
	var builder strings.Builder
	builder.Grow(nodes * 88)
	for i := 0; i < nodes; i++ {
		fmt.Fprintf(&builder,
			"node-%06d arg-%d port=%d active=#true label=value-%d /* comment %d */\n",
			i, i, 8080+i%1000, i, i)
	}
	return []byte(builder.String())
}

func BenchmarkParseNoHandler(b *testing.B) {
	data := benchmarkDocument(120000)
	b.SetBytes(int64(len(data)))
	b.ResetTimer()
	for i := 0; i < b.N; i++ {
		if err := Parse(data, func(Event) {}); err != nil {
			b.Fatal(err)
		}
	}
}

func BenchmarkParseValidationOnly(b *testing.B) {
	data := benchmarkDocument(120000)
	b.SetBytes(int64(len(data)))
	b.ResetTimer()
	for i := 0; i < b.N; i++ {
		if err := Parse(data, nil); err != nil {
			b.Fatal(err)
		}
	}
}

func benchmarkNodesOnly(nodes int) []byte {
	var builder strings.Builder
	builder.Grow(nodes * 12)
	for i := 0; i < nodes; i++ {
		fmt.Fprintf(&builder, "node-%06d\n", i)
	}
	return []byte(builder.String())
}

func BenchmarkParseNodesOnly(b *testing.B) {
	data := benchmarkNodesOnly(200000)
	b.SetBytes(int64(len(data)))
	b.ResetTimer()
	for i := 0; i < b.N; i++ {
		if err := Parse(data, func(Event) {}); err != nil {
			b.Fatal(err)
		}
	}
}

func BenchmarkParseLargeRawString(b *testing.B) {
	payload := bytes.Repeat([]byte("echo 'hello world' && cd /tmp/path\\to\\dir; "), 200000)
	data := make([]byte, 0, len(payload)+8)
	data = append(data, "node #\""...)
	data = append(data, payload...)
	data = append(data, "\"#\n"...)
	b.SetBytes(int64(len(data)))
	b.ResetTimer()
	for i := 0; i < b.N; i++ {
		if err := Parse(data, func(Event) {}); err != nil {
			b.Fatal(err)
		}
	}
}

func BenchmarkParseCollectEvents(b *testing.B) {
	data := benchmarkDocument(20000)
	b.SetBytes(int64(len(data)))
	b.ResetTimer()
	for i := 0; i < b.N; i++ {
		collector := &EventCollector{}
		if err := Parse(data, collector.Handle); err != nil {
			b.Fatal(err)
		}
	}
}

func BenchmarkFeed4KiBChunks(b *testing.B) {
	data := benchmarkDocument(120000)
	b.SetBytes(int64(len(data)))
	b.ResetTimer()
	for i := 0; i < b.N; i++ {
		parser := NewParser(func(Event) {})
		for start := 0; start < len(data); start += 4096 {
			end := start + 4096
			if end > len(data) {
				end = len(data)
			}
			if err := parser.Feed(data[start:end]); err != nil {
				b.Fatal(err)
			}
		}
		if err := parser.Close(); err != nil {
			b.Fatal(err)
		}
	}
}
