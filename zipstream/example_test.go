package zipstream_test

import (
	"archive/zip"
	"bytes"
	"fmt"

	"formal.local/w11-3a34e05762/zipstream"
)

// ExampleParser shows feeding an archive one byte at a time and recovering
// the entry sequence with the standard-library archive as the generator.
func ExampleParser() {
	var buf bytes.Buffer
	zw := zip.NewWriter(&buf)
	w, _ := zw.Create("hello.txt")
	_, _ = w.Write([]byte("hello audit stream"))
	_ = zw.Close()
	data := buf.Bytes()

	collector := zipstream.NewCollector()
	parser := zipstream.NewParser(collector)
	for i := 0; i < len(data); i++ {
		if err := parser.Feed(data[i : i+1]); err != nil {
			panic(err)
		}
	}
	if err := parser.Finish(); err != nil {
		panic(err)
	}

	for _, rec := range collector.Records() {
		fmt.Printf("%s method=%d bytes=%d\n", rec.Entry.Name, rec.Entry.Method, len(rec.Payload))
	}
	// Output:
	// hello.txt method=8 bytes=18
}
