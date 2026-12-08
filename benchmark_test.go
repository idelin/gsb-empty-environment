package openmetrics_test

import (
	"bytes"
	"testing"

	"formal.local/w09-81291331d6"
)

func BenchmarkStreamMillionLines(b *testing.B) {
	document := bytes.Repeat([]byte("bench_metric{node=\"node-0\", zone=\"cn-east\"} 1.25e3 1700000000\n"), 1_000_000)
	b.SetBytes(int64(len(document)))
	b.ReportAllocs()

	for iteration := 0; iteration < b.N; iteration++ {
		parser := openmetrics.NewParser(openmetrics.WithSampleHandler(func(openmetrics.Sample) {}))
		for start := 0; start < len(document); start += 4096 {
			end := start + 4096
			if end > len(document) {
				end = len(document)
			}
			if _, err := parser.Write(document[start:end]); err != nil {
				b.Fatal(err)
			}
		}
		parser.Finish()
	}
}

func BenchmarkParseBytesMillionLines(b *testing.B) {
	document := bytes.Repeat([]byte("bench_metric{node=\"node-0\", zone=\"cn-east\"} 1.25e3 1700000000\n"), 1_000_000)
	b.SetBytes(int64(len(document)))
	b.ReportAllocs()

	for iteration := 0; iteration < b.N; iteration++ {
		result := openmetrics.ParseBytes(document)
		if len(result.Samples) != 1_000_000 || len(result.Errors) != 0 {
			b.Fatalf("unexpected result: %d samples, %d errors", len(result.Samples), len(result.Errors))
		}
	}
}
