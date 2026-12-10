package zipstream

import (
	"compress/flate"
	"errors"
	"hash"
	"hash/crc32"
	"io"
)

// inflateByteReader is the source handed to compress/flate. It implements
// io.ByteReader so flate consumes input directly instead of wrapping an
// extra bufio.Reader (which could read past the deflate stream into the
// trailing data descriptor).
//
// Every delivered byte is counted exactly: ReadByte performs a one-byte
// pipe read, while bulk Read serves the stored-block path. Consequently
// consumed is the exact compressed-stream boundary and the parser never
// has to recover prefetched descriptor bytes.
type inflateByteReader struct {
	pr       *io.PipeReader
	bulk     bool
	fill     [inflateFillSize]byte
	buf      []byte
	consumed int64
}

const inflateFillSize = 4096

func (r *inflateByteReader) Read(p []byte) (int, error) {
	if r.bulk && len(r.buf) > 0 {
		n := copy(p, r.buf)
		r.buf = r.buf[n:]
		r.consumed += int64(n)
		return n, nil
	}
	n, err := r.pr.Read(p)
	r.consumed += int64(n)
	return n, err
}

func (r *inflateByteReader) ReadByte() (byte, error) {
	if r.bulk {
		if len(r.buf) == 0 {
			n, err := r.pr.Read(r.fill[:])
			r.buf = r.fill[:n]
			if n == 0 {
				return 0, err
			}
		}
		c := r.buf[0]
		r.buf = r.buf[1:]
		r.consumed++
		return c, nil
	}
	var b [1]byte
	n, err := r.pr.Read(b[:])
	r.consumed += int64(n)
	if n == 1 {
		return b[0], nil
	}
	return 0, err
}

type pumpResult struct {
	err        error
	handlerErr error
	crc        uint32
	size       int64
	consumed   int64
}

// deflatePump bridges push-fed compressed bytes (Parser goroutine) to the
// synchronous flate reader running on its own goroutine. The unbuffered
// io.Pipe provides backpressure and copies bytes, so caller-owned chunks
// can be reused immediately after Feed returns.
type deflatePump struct {
	pw     *io.PipeWriter
	reader *inflateByteReader
	dec    io.ReadCloser
	resCh  chan pumpResult
	out    []byte
	hash   hash.Hash32
	size   int64
}

func startDeflatePump(h Handler, out []byte, bulk bool) *deflatePump {
	pr, pw := io.Pipe()
	br := &inflateByteReader{pr: pr, bulk: bulk}
	dec := flate.NewReader(br)
	p := &deflatePump{
		pw:     pw,
		reader: br,
		dec:    dec,
		resCh:  make(chan pumpResult, 1),
		out:    out,
		hash:   crc32.NewIEEE(),
	}
	go p.run(h)
	return p
}

func (p *deflatePump) run(h Handler) {
	res := pumpResult{}
	defer func() { p.resCh <- res }()
	defer p.reader.pr.Close()

	for {
		n, err := p.dec.Read(p.out)
		if n > 0 {
			p.hash.Write(p.out[:n])
			p.size += int64(n)
			if herr := h.OnPayload(p.out[:n]); herr != nil {
				res.handlerErr = herr
				res.err = herr
				res.crc = p.hash.Sum32()
				res.size = p.size
				res.consumed = p.reader.consumed
				_ = p.dec.Close()
				_ = p.reader.pr.CloseWithError(herr)
				return
			}
		}
		if err == nil {
			continue
		}
		res.crc = p.hash.Sum32()
		res.size = p.size
		res.consumed = p.reader.consumed
		if err == io.EOF {
			res.err = nil
			return
		}
		res.err = err
		_ = p.dec.Close()
		_ = p.reader.pr.CloseWithError(err)
		return
	}
}

// abort unblocks a pump that is waiting for more input at end-of-stream.
func (p *deflatePump) abort(err error) {
	_ = p.pw.CloseWithError(err)
	<-p.resCh
}

// mapPumpError translates a decompression failure into a stream-offset
// annotated parse error. CorruptInputError is relative to the compressed
// payload start, so add payloadAbs to obtain the absolute offset.
func mapPumpError(res pumpResult, payloadAbs int64) error {
	if res.handlerErr != nil {
		return res.handlerErr
	}
	var corrupt flate.CorruptInputError
	if errors.As(res.err, &corrupt) {
		return newError(payloadAbs+int64(corrupt), ErrDeflate,
			"corrupt DEFLATE stream near compressed byte %d: %v", int64(corrupt), res.err)
	}
	return newError(payloadAbs+res.consumed, ErrDeflate, "decompression failed: %v", res.err)
}
