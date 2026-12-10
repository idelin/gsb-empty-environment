package tarstream

import (
	"archive/tar"
	"bytes"
	"errors"
	"fmt"
	"io"
	"math/rand"
	"strings"
	"testing"
)

type testFile struct {
	Name     string
	Linkname string
	Body     []byte
	Mode     int64
	Typeflag byte
	PAX      map[string]string
}

func buildArchive(t *testing.T, format tar.Format, files []testFile) []byte {
	t.Helper()
	var buf bytes.Buffer
	tw := tar.NewWriter(&buf)
	for _, f := range files {
		tf := f.Typeflag
		if tf == 0 {
			tf = tar.TypeReg
		}
		h := &tar.Header{
			Name:       f.Name,
			Linkname:   f.Linkname,
			Mode:       f.Mode,
			Size:       int64(len(f.Body)),
			Typeflag:   tf,
			PAXRecords: f.PAX,
			Format:     format,
		}
		if h.Mode == 0 {
			h.Mode = 0o644
		}
		if err := tw.WriteHeader(h); err != nil {
			t.Fatalf("write header: %v", err)
		}
		if _, err := tw.Write(f.Body); err != nil {
			t.Fatalf("write body: %v", err)
		}
	}
	if err := tw.Close(); err != nil {
		t.Fatalf("close tar writer: %v", err)
	}
	return buf.Bytes()
}

func reference(t *testing.T, data []byte) []Record {
	t.Helper()
	tr := tar.NewReader(bytes.NewReader(data))
	var out []Record
	for {
		h, err := tr.Next()
		if err == io.EOF {
			break
		}
		if err != nil {
			t.Fatalf("reference read: %v", err)
		}
		body, err := io.ReadAll(tr)
		if err != nil {
			t.Fatalf("reference body: %v", err)
		}
		e := &Entry{
			Name:     h.Name,
			Linkname: h.Linkname,
			Size:     h.Size,
			Mode:     h.Mode,
			Uid:      h.Uid,
			Gid:      h.Gid,
			Typeflag: h.Typeflag,
		}
		out = append(out, Record{Entry: e, Data: body})
	}
	return out
}

func feedInChunks(t *testing.T, data []byte, sizes ...int) ([]Record, error) {
	t.Helper()
	p := NewParser()
	var records []Record
	current := -1
	pos := 0
	for pos < len(data) {
		n := 1
		if len(sizes) != 0 {
			n = sizes[pos%len(sizes)]
			if n <= 0 {
				n = 1
			}
		}
		if n > len(data)-pos {
			n = len(data) - pos
		}
		events, err := p.Feed(data[pos : pos+n])
		for _, ev := range events {
			switch ev.Type {
			case EventEntry:
				records = append(records, Record{Entry: ev.Entry})
				current = len(records) - 1
			case EventData:
				if current >= 0 {
					records[current].Data = append(records[current].Data, ev.Data...)
				}
			}
		}
		pos += n
		if err != nil {
			return records, err
		}
	}
	if err := p.Finish(); err != nil {
		return records, err
	}
	return records, nil
}

func compareRecords(t *testing.T, got, want []Record) {
	t.Helper()
	if len(got) != len(want) {
		t.Fatalf("got %d entries, want %d", len(got), len(want))
	}
	for i := range want {
		g, w := got[i].Entry, want[i].Entry
		if g.Name != w.Name || g.Linkname != w.Linkname || g.Size != w.Size ||
			g.Mode != w.Mode || g.Uid != w.Uid || g.Gid != w.Gid ||
			g.Typeflag != w.Typeflag {
			t.Fatalf("entry %d mismatch: got %+v want %+v", i, g, w)
		}
		if !bytes.Equal(got[i].Data, want[i].Data) {
			t.Fatalf("entry %d payload mismatch: got %q want %q", i, got[i].Data, want[i].Data)
		}
	}
}

func TestIncrementalMatchesArchiveTar(t *testing.T) {
	longPAX := strings.Repeat("directory/", 20) + "file.txt"
	files := []testFile{
		{Name: "short.txt", Body: []byte("hello"), Mode: 0o600},
		{Name: longPAX, Body: bytes.Repeat([]byte("x"), 1003), Mode: 0o644,
			PAX: map[string]string{
				"SCHILY.xattr.user.role":   "container",
				"LIBARCHIVE.xattr.user.id": "42",
			}},
		{Name: "empty", Body: nil, Mode: 0o644},
		{Name: "symlink", Linkname: "short.txt", Mode: 0o777, Typeflag: tar.TypeSymlink},
		{Name: "dir/", Mode: 0o755, Typeflag: tar.TypeDir},
	}
	data := buildArchive(t, tar.FormatPAX, files)
	want := reference(t, data)

	patterns := [][]int{{1}, {511}, {512}, {513}, {2, 3, 5, 7, 11, 509}, {100, 612, 17}}
	for _, pattern := range patterns {
		got, err := feedInChunks(t, data, pattern...)
		if err != nil {
			t.Fatalf("pattern %v: %v", pattern, err)
		}
		compareRecords(t, got, want)
	}

	random := rand.New(rand.NewSource(1))
	for i := 0; i < 30; i++ {
		var chunks []int
		remaining := len(data)
		for remaining > 0 {
			n := random.Intn(700) + 1
			if n > remaining {
				n = remaining
			}
			chunks = append(chunks, n)
			remaining -= n
		}
		got, err := feedInChunks(t, data, chunks...)
		if err != nil {
			t.Fatalf("random split %d: %v", i, err)
		}
		compareRecords(t, got, want)
	}
}

func TestGNUAndPAXLongNames(t *testing.T) {
	long := strings.Repeat("nested/very-long-", 15) + "payload.bin"
	data := buildArchive(t, tar.FormatGNU, []testFile{{Name: long, Body: []byte("gnu")}})
	got, err := feedInChunks(t, data, 1)
	if err != nil {
		t.Fatal(err)
	}
	want := reference(t, data)
	compareRecords(t, got, want)

	data = buildArchive(t, tar.FormatPAX, []testFile{{Name: long, Body: []byte("pax")}})
	got, err = feedInChunks(t, data, 1)
	if err != nil {
		t.Fatal(err)
	}
	want = reference(t, data)
	compareRecords(t, got, want)
}

func TestExactOffsetsAndReset(t *testing.T) {
	data := buildArchive(t, tar.FormatPAX, []testFile{{Name: "ok", Body: []byte("one")}})
	header2 := 512 + 512
	if len(data) < header2+512 {
		t.Fatalf("unexpected archive length %d", len(data))
	}

	corrupt := append([]byte(nil), data...)
	corrupt[header2+148] ^= 1
	p := NewParser()
	_, err := p.Feed(corrupt)
	var te *Error
	if !errors.As(err, &te) {
		t.Fatalf("want *Error, got %T %v", err, err)
	}
	if te.Kind != KindChecksum || te.Offset != int64(header2) {
		t.Fatalf("checksum error = %+v", te)
	}
	if !errors.Is(err, ErrChecksum) {
		t.Fatalf("errors.Is ErrChecksum = false")
	}

	p.Reset()
	if _, err := p.Feed(data); err != nil {
		t.Fatalf("after reset: %v", err)
	}
	if err := p.Finish(); err != nil {
		t.Fatalf("after reset finish: %v", err)
	}
}

func TestTruncatedAndMissingEnd(t *testing.T) {
	data := buildArchive(t, tar.FormatGNU, []testFile{{Name: "truncated", Body: []byte("abcdef")}})
	bodyStart := 512
	cut := bodyStart + 3
	p := NewParser()
	if _, err := p.Feed(data[:cut]); err != nil {
		t.Fatal(err)
	}
	err := p.Finish()
	var te *Error
	if !errors.As(err, &te) || te.Kind != KindTruncatedBody || te.Offset != int64(cut) {
		t.Fatalf("truncated body error = %#v", err)
	}
	if !errors.Is(err, ErrTruncatedBody) {
		t.Fatalf("errors.Is ErrTruncatedBody = false")
	}

	p.Reset()
	if _, err := p.Feed(data[:len(data)-2*512]); err != nil {
		t.Fatal(err)
	}
	err = p.Finish()
	if !errors.As(err, &te) || te.Kind != KindMissingEndMarker || te.Offset != int64(len(data)-2*512) {
		t.Fatalf("missing end error = %#v", err)
	}

	p.Reset()
	oneZero := append(append([]byte(nil), data...), make([]byte, 512)...)
	oneZero = oneZero[:len(data)+512]
	oneZero[bodyStart+4] = 0
	_ = oneZero
}

func TestSingleZeroIsNotEnd(t *testing.T) {
	data := buildArchive(t, tar.FormatPAX, []testFile{{Name: "a", Body: []byte("x")}})
	// buildArchive ends with two zero blocks; remove the second.
	one := data[:len(data)-512]
	p := NewParser()
	if _, err := p.Feed(one); err != nil {
		t.Fatalf("feed: %v", err)
	}
	err := p.Finish()
	var te *Error
	if !errors.As(err, &te) || te.Kind != KindMissingEndMarker {
		t.Fatalf("single zero error = %#v", err)
	}
	if te.Offset != int64(len(one)) {
		t.Fatalf("offset = %d, want %d", te.Offset, len(one))
	}
}

func TestPathTraversalRejected(t *testing.T) {
	for _, name := range []string{"../escape", "a/../../b", "/absolute", `..\\escape`, "C:/escape"} {
		data := buildArchive(t, tar.FormatGNU, []testFile{{Name: name, Body: []byte("x")}})
		p := NewParser()
		_, err := p.Feed(data)
		if !errors.Is(err, ErrPathTraversal) {
			t.Fatalf("%q: want path traversal, got %v", name, err)
		}
	}
}

func TestExcessiveSizeRejected(t *testing.T) {
	data := buildArchive(t, tar.FormatPAX, []testFile{{Name: "small", Body: []byte("x")}})
	corrupt := append([]byte(nil), data...)
	// Replace the size field with a syntactically valid but excessive octal
	// value, then repair the checksum.
	copy(corrupt[124:136], []byte("777777777777"))
	rewriteChecksum(corrupt[:512])
	p := NewParser()
	_, err := p.Feed(corrupt)
	if !errors.Is(err, ErrSize) {
		t.Fatalf("want ErrSize, got %v", err)
	}
}

func rewriteChecksum(header []byte) {
	for i := 148; i < 156; i++ {
		header[i] = 0
	}
	sum := 0
	for _, b := range header {
		sum += int(b)
	}
	copy(header[148:156], fmt.Sprintf("%06o\x00 ", sum))
}

func TestBadOctalAndChecksum(t *testing.T) {
	data := buildArchive(t, tar.FormatPAX, []testFile{{Name: "x"}})
	bad := append([]byte(nil), data...)
	bad[100] = '8'
	p := NewParser()
	_, err := p.Feed(bad)
	if !errors.Is(err, ErrChecksum) {
		t.Fatalf("want checksum failure after field corruption, got %v", err)
	}
}
