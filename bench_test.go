package sparql

import (
	"bytes"
	"io"
	"testing"
)

type discardHandler struct{}

func (discardHandler) HandleEvent(Event) error { return nil }

type repeatingScriptReader struct {
	block     []byte
	offset    int
	remaining int64
}

func (r *repeatingScriptReader) Read(p []byte) (int, error) {
	if r.remaining <= 0 {
		return 0, io.EOF
	}
	total := 0
	for len(p) > 0 && r.remaining > 0 {
		if r.offset >= len(r.block) {
			r.offset = 0
		}
		n := copy(p, r.block[r.offset:])
		r.offset += n
		p = p[n:]
		total += n
		r.remaining -= int64(n)
	}
	if total == 0 {
		return 0, io.EOF
	}
	if r.remaining == 0 {
		return total, io.EOF
	}
	return total, nil
}

func benchmarkScriptBlock() []byte {
	return []byte(`PREFIX ex: <http://example.org/ns#>
PREFIX xsd: <http://www.w3.org/2001/XMLSchema#>
SELECT ?s ?p ?o WHERE {
  ?s ex:name "Alice Example"@en ;
     ex:age 42 ;
     ex:score 1.5e2 ;
     ex:link <http://example.org/resource/123> ;
     ex:escaped ex:foo\-bar ;
     ex:typed "7"^^xsd:integer .
  OPTIONAL { ?s ex:friend ?f }
  FILTER(?age > 18)
}
INSERT DATA { ex:batch ex:item "value with \u0041 and newline\n" } ;
DELETE WHERE { ?old ex:status ?status } ;
`)
}

func BenchmarkParseRepeatedScript(b *testing.B) {
	block := benchmarkScriptBlock()
	const repetitions = 200000
	targetBytes := int64(len(block)) * repetitions
	b.SetBytes(targetBytes)
	b.ResetTimer()
	for i := 0; i < b.N; i++ {
		reader := &repeatingScriptReader{block: block, remaining: targetBytes}
		if err := ParseReader(reader, discardHandler{}); err != nil {
			b.Fatal(err)
		}
	}
}

func BenchmarkParseBytesRepeated(b *testing.B) {
	block := benchmarkScriptBlock()
	data := bytes.Repeat(block, 2000)
	b.SetBytes(int64(len(data)))
	b.ResetTimer()
	for i := 0; i < b.N; i++ {
		if err := ParseBytes(data, discardHandler{}); err != nil {
			b.Fatal(err)
		}
	}
}

func BenchmarkRawByteScan(b *testing.B) {
	data := bytes.Repeat(benchmarkScriptBlock(), 2000)
	b.SetBytes(int64(len(data)))
	var braces int
	b.ResetTimer()
	for i := 0; i < b.N; i++ {
		for _, c := range data {
			if c == '{' {
				braces++
			}
		}
	}
	if braces == 0 {
		b.Fatal("no braces")
	}
}

func BenchmarkScannerOnly(b *testing.B) {
	data := bytes.Repeat(benchmarkScriptBlock(), 2000)
	b.SetBytes(int64(len(data)))
	b.ResetTimer()
	for i := 0; i < b.N; i++ {
		scanner := NewScanner(func(Token) error { return nil })
		if err := scanner.Feed(data); err != nil {
			b.Fatal(err)
		}
		if err := scanner.Finish(); err != nil {
			b.Fatal(err)
		}
	}
}

func BenchmarkParseChunkedWorstCase(b *testing.B) {
	block := benchmarkScriptBlock()
	const repetitions = 200000
	targetBytes := int64(len(block)) * repetitions
	b.SetBytes(targetBytes)
	b.ResetTimer()
	for i := 0; i < b.N; i++ {
		parser := NewParser(discardHandler{})
		reader := &repeatingScriptReader{block: block, remaining: targetBytes}
		buf := make([]byte, 4096)
		for {
			n, err := reader.Read(buf)
			if n > 0 {
				if _, writeErr := parser.Write(buf[:n]); writeErr != nil {
					b.Fatal(writeErr)
				}
			}
			if err == io.EOF {
				break
			}
			if err != nil {
				b.Fatal(err)
			}
		}
		if err := parser.Close(); err != nil {
			b.Fatal(err)
		}
	}
}
