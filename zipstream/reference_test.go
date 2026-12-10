package zipstream_test

import (
	"archive/zip"
	"bytes"
	"hash/crc32"
	"io"
	"testing"

	"formal.local/w11-3a34e05762/zipstream"
)

func allChunkPlans() []chunkPlan {
	return []chunkPlan{
		fixedPlan(1),
		fixedPlan(2),
		fixedPlan(3),
		fixedPlan(4),
		fixedPlan(7),
		fixedPlan(13),
		fixedPlan(31),
		fixedPlan(32),
		fixedPlan(33),
		fixedPlan(64),
		fixedPlan(257),
		fixedPlan(4096),
		randomPlan(7, 7),
		randomPlan(11, 64),
		randomPlan(23, 512),
		randomPlan(42, 4096),
	}
}

// TestReferenceArchiveChunkMatrix feeds real archive/zip output (streaming
// descriptors with zero front lengths, signed 16-byte descriptors, UTF-8
// names, timestamp extras, Store and Deflate, directory entry and a large
// highly-compressible entry) under every chunking strategy and compares the
// recovered sequence 100% with the standard library reader.
func TestReferenceArchiveChunkMatrix(t *testing.T) {
	corpus := []refEntry{
		{Name: "hello.txt", Method: zip.Deflate, Content: repeatBytes("hello-zipstream-", 200)},
		{Name: "data/blob.bin", Method: zip.Store, Content: randomBytes(4096, 11)},
		{Name: "dir/", Method: zip.Store},
		{Name: "嵌套/文件-é.txt", Method: zip.Deflate, Content: repeatBytes("审计网关-路径穿越拦截-", 120)},
		{Name: "empty.txt", Method: zip.Deflate},
		{Name: "empty-store.bin", Method: zip.Store},
		{Name: "deep/a/b/c/notes.md", Method: zip.Deflate, Content: repeatBytes("sequential-stream-audit ", 400)},
		{Name: "big/zeros-256k.bin", Method: zip.Deflate, Content: bytes.Repeat([]byte{0}, 256<<10)},
		{Name: "big/rand-8k.bin", Method: zip.Store, Content: randomBytes(8192, 22)},
	}
	data := buildReferenceZip(t, corpus, true)
	want := readReferenceZip(t, data)
	if len(want) != len(corpus) {
		t.Fatalf("reference reader saw %d entries, builder had %d", len(want), len(corpus))
	}

	for _, plan := range allChunkPlans() {
		t.Run(plan.name, func(t *testing.T) {
			c, err := parseBytes(t, data, plan)
			if err != nil {
				t.Fatalf("parse: %v", err)
			}
			records := c.Records()
			if len(records) != len(want) {
				t.Fatalf("got %d records, want %d", len(records), len(want))
			}
			for i, w := range want {
				got := records[i]
				e := got.Entry
				if e.Name != w.Name {
					t.Errorf("[%d] name = %q, want %q", i, e.Name, w.Name)
				}
				if e.Method != w.Method {
					t.Errorf("[%d] %q method = %d, want %d", i, w.Name, e.Method, w.Method)
				}
				if !bytes.Equal(got.Payload, w.Content) {
					t.Errorf("[%d] %q payload mismatch: got %d bytes want %d", i, w.Name, len(got.Payload), len(w.Content))
				}
				if e.CRC32 != crc32.ChecksumIEEE(w.Content) {
					t.Errorf("[%d] %q crc = %08x, want %08x", i, w.Name, e.CRC32, crc32.ChecksumIEEE(w.Content))
				}
				if e.UncompressedSize != int64(len(w.Content)) {
					t.Errorf("[%d] %q usize = %d, want %d", i, w.Name, e.UncompressedSize, len(w.Content))
				}
				if w.Method == zip.Store && e.CompressedSize != int64(len(w.Content)) {
					t.Errorf("[%d] %q store csize = %d, want %d", i, w.Name, e.CompressedSize, len(w.Content))
				}
				if e.HeaderOffset < 0 || int(e.HeaderOffset+4) > len(data) {
					t.Fatalf("[%d] bad HeaderOffset %d", i, e.HeaderOffset)
				}
				if magic := data[e.HeaderOffset : e.HeaderOffset+4]; !bytes.Equal(magic, []byte{0x50, 0x4b, 0x03, 0x04}) {
					t.Errorf("[%d] %q HeaderOffset %d points at % x", i, w.Name, e.HeaderOffset, magic)
				}
				if w.Name == "dir/" {
					if e.DataDescriptor {
						t.Errorf("directory %q should not have a data descriptor", w.Name)
					}
					continue
				}
				if !e.DataDescriptor || !e.DescriptorSigned {
					t.Errorf("[%d] %q expected signed streaming descriptor, got desc=%v signed=%v",
						i, w.Name, e.DataDescriptor, e.DescriptorSigned)
				}
				if e.Zip64 {
					t.Errorf("[%d] %q unexpectedly marked ZIP64", i, w.Name)
				}
			}
		})
	}
}

// TestParseReaderOneByte verifies the io.Reader convenience path with a
// reader that returns exactly one byte per Read.
func TestParseReaderOneByte(t *testing.T) {
	corpus := []refEntry{
		{Name: "a.txt", Method: zip.Deflate, Content: repeatBytes("one-byte-feed-", 64)},
		{Name: "b.bin", Method: zip.Store, Content: randomBytes(512, 7)},
	}
	data := buildReferenceZip(t, corpus, false)
	want := readReferenceZip(t, data)
	c := zipstream.NewCollector()
	if err := zipstream.Parse(&oneByteReader{data: data}, c); err != nil {
		t.Fatalf("Parse: %v", err)
	}
	records := c.Records()
	if len(records) != len(want) {
		t.Fatalf("got %d records want %d", len(records), len(want))
	}
	for i, w := range want {
		if records[i].Entry.Name != w.Name || !bytes.Equal(records[i].Payload, w.Content) {
			t.Fatalf("entry %d mismatch: %+v", i, records[i].Entry)
		}
	}
}

type oneByteReader struct {
	data []byte
	off  int
}

func (r *oneByteReader) Read(p []byte) (int, error) {
	if r.off >= len(r.data) {
		return 0, io.EOF
	}
	if len(p) == 0 {
		return 0, nil
	}
	p[0] = r.data[r.off]
	r.off++
	return 1, nil
}
