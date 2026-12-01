package openpgp

import (
	"bytes"
	"compress/bzip2"
	"compress/flate"
	"compress/zlib"
	"encoding/binary"
	"errors"
	"fmt"
	"io"
)

// Tag is an OpenPGP packet tag.
type Tag uint8

const (
	TagSignature              Tag = 2
	TagPublicKey              Tag = 6
	TagCompressedData         Tag = 8
	TagSymmetricEncryptedData Tag = 9
	TagLiteralData            Tag = 11
	TagUserID                 Tag = 13
	TagPublicSubkey           Tag = 14
	TagSEIPD                  Tag = 18
	TagMDC                    Tag = 19

	// Common spelling aliases.
	TagSymmetricallyEncryptedData = TagSymmetricEncryptedData
	TagPublicSubKey               = TagPublicSubkey
)

// PacketTag and the format aliases are provided for callers that prefer the
// RFC terminology.
type PacketTag = Tag

const (
	OldFormat = HeaderOld
	NewFormat = HeaderNew
)

func (t Tag) String() string {
	switch t {
	case TagSignature:
		return "Signature"
	case TagPublicKey:
		return "Public-Key"
	case TagCompressedData:
		return "Compressed Data"
	case TagSymmetricEncryptedData:
		return "Symmetrically Encrypted Data"
	case TagLiteralData:
		return "Literal Data"
	case TagUserID:
		return "User ID"
	case TagPublicSubkey:
		return "Public-Subkey"
	case TagSEIPD:
		return "SEIPD"
	case TagMDC:
		return "MDC"
	default:
		return fmt.Sprintf("Tag(%d)", uint8(t))
	}
}

// HeaderFormat identifies the OpenPGP packet header encoding.
type HeaderFormat uint8

const (
	HeaderOld HeaderFormat = iota
	HeaderNew
)

// Packet contains a fully buffered packet body. Children is populated only for
// a Compressed Data packet after bounded expansion.
type Packet struct {
	Tag      Tag
	Format   HeaderFormat
	Body     []byte
	Children []Packet
	Offset   int64
}

// Config controls hard resource limits and the opt-out for forensic parsing of
// the obsolete Tag 9 packet. The zero value is not used directly; call
// DefaultConfig or pass options to the parse functions.
type Config struct {
	MaxPacketSize       uint64
	MaxMessageSize      uint64
	MaxCompressedSize   uint64
	MaxCompressionDepth int
	MaxPackets          int
	AllowInsecureTag9   bool
}

const (
	DefaultMaxPacketSize     = 64 << 20
	DefaultMaxMessageSize    = 128 << 20
	DefaultMaxCompressedSize = 64 << 20
	DefaultMaxPackets        = 1 << 20
)

// DefaultConfig returns the secure parser defaults. Tag 9 parsing is disabled,
// and only one compressed-data layer is accepted.
func DefaultConfig() Config {
	return Config{
		MaxPacketSize:       DefaultMaxPacketSize,
		MaxMessageSize:      DefaultMaxMessageSize,
		MaxCompressedSize:   DefaultMaxCompressedSize,
		MaxCompressionDepth: 1,
		MaxPackets:          DefaultMaxPackets,
	}
}

// Option customizes packet parsing.
type Option func(*Config)

func WithMaxPacketSize(n uint64) Option {
	return func(c *Config) {
		if n > 0 {
			c.MaxPacketSize = n
		}
	}
}

func WithMaxMessageSize(n uint64) Option {
	return func(c *Config) {
		if n > 0 {
			c.MaxMessageSize = n
		}
	}
}

func WithMaxCompressedSize(n uint64) Option {
	return func(c *Config) {
		if n > 0 {
			c.MaxCompressedSize = n
		}
	}
}

func WithMaxCompressionDepth(n int) Option {
	return func(c *Config) {
		if n >= 0 {
			c.MaxCompressionDepth = n
		}
	}
}

func WithMaxPackets(n int) Option {
	return func(c *Config) {
		if n > 0 {
			c.MaxPackets = n
		}
	}
}

// WithInsecureTag9Parsing is intended only for forensic inspection. Even when
// enabled, DecryptSEIPD rejects Tag 9 and no API returns its plaintext.
func WithInsecureTag9Parsing() Option {
	return func(c *Config) { c.AllowInsecureTag9 = true }
}

func makeConfig(opts []Option) Config {
	c := DefaultConfig()
	for _, opt := range opts {
		if opt != nil {
			opt(&c)
		}
	}
	return c
}

// ParsePackets parses a complete OpenPGP packet stream. Compressed Data
// packets are expanded only within the configured size and depth limits and
// their nested packets are placed in Packet.Children.
func ParsePackets(data []byte, opts ...Option) ([]Packet, error) {
	cfg := makeConfig(opts)
	r := &packetReader{
		r:      bytes.NewReader(data),
		cfg:    cfg,
		offset: 0,
	}
	packets, err := r.readAll(0)
	if err != nil {
		return nil, err
	}
	return packets, nil
}

// ParsePacket parses a stream that must contain exactly one packet.
func ParsePacket(data []byte, opts ...Option) (Packet, error) {
	packets, err := ParsePackets(data, opts...)
	if err != nil {
		return Packet{}, err
	}
	if len(packets) != 1 {
		return Packet{}, fmt.Errorf("%w: got %d packets, want 1", ErrInvalidPacket, len(packets))
	}
	return packets[0], nil
}

// FlattenPackets returns packets in wire order and recurses into safely
// expanded compressed-data children. The compressed wrapper itself is not
// returned.
func FlattenPackets(packets []Packet) []Packet {
	var out []Packet
	for _, p := range packets {
		if p.Tag == TagCompressedData {
			out = append(out, FlattenPackets(p.Children)...)
			continue
		}
		out = append(out, p)
	}
	return out
}

// ReadPackets parses packets from r until EOF.
func ReadPackets(r io.Reader, opts ...Option) ([]Packet, error) {
	cfg := makeConfig(opts)
	pr := &packetReader{r: r, cfg: cfg}
	return pr.readAll(0)
}

// PacketReader is a streaming packet reader. Next returns io.EOF at the clean
// end of the stream. A partial body length sequence that ends at EOF is
// reported as ErrTruncated, not io.EOF.
type PacketReader struct {
	pr *packetReader
}

func NewPacketReader(r io.Reader, opts ...Option) *PacketReader {
	return &PacketReader{pr: &packetReader{r: r, cfg: makeConfig(opts)}}
}

func (r *PacketReader) Next() (Packet, error) {
	if r == nil || r.pr == nil {
		return Packet{}, ErrInvalidPacket
	}
	if r.pr.count >= r.pr.cfg.MaxPackets {
		return Packet{}, ErrTooManyPackets
	}
	p, err := r.pr.readOne(0)
	if err != nil {
		return Packet{}, err
	}
	r.pr.count++
	return p, nil
}

type packetReader struct {
	r      io.Reader
	cfg    Config
	offset int64
	count  int
}

func (r *packetReader) readAll(depth int) ([]Packet, error) {
	var packets []Packet
	for {
		if len(packets) >= r.cfg.MaxPackets {
			return nil, ErrTooManyPackets
		}
		p, err := r.readOne(depth)
		if err == io.EOF {
			return packets, nil
		}
		if err != nil {
			return nil, err
		}
		packets = append(packets, p)
	}
}

func (r *packetReader) readOne(depth int) (Packet, error) {
	start := r.offset
	var first [1]byte
	if err := r.readFull(first[:]); err != nil {
		if err == io.EOF {
			return Packet{}, io.EOF
		}
		return Packet{}, parseError(start, err)
	}
	if first[0]&0x80 == 0 {
		return Packet{}, parseError(start, ErrInvalidPacket)
	}

	var (
		tag    Tag
		format HeaderFormat
		body   []byte
		err    error
	)
	if first[0]&0x40 != 0 {
		format = HeaderNew
		tag = Tag(first[0] & 0x3f)
		body, _, err = r.readNewBody(tag)
	} else {
		format = HeaderOld
		tag = Tag((first[0] >> 2) & 0x0f)
		body, err = r.readOldBody(first[0] & 0x03)
	}
	if err != nil {
		return Packet{}, parseError(start, err)
	}
	if !isSupportedTag(tag) {
		return Packet{}, parseError(start, fmt.Errorf("%w: %s", ErrUnsupportedTag, tag))
	}
	if tag == TagSymmetricEncryptedData && !r.cfg.AllowInsecureTag9 {
		return Packet{}, parseError(start, ErrInsecureTag9)
	}
	if tag == TagMDC && len(body) != 20 {
		return Packet{}, parseError(start, fmt.Errorf("%w: MDC body is %d bytes", ErrInvalidPacket, len(body)))
	}
	if err := validatePacketBody(tag, body); err != nil {
		return Packet{}, parseError(start, err)
	}

	p := Packet{Tag: tag, Format: format, Body: body, Offset: start}
	if tag == TagCompressedData {
		if depth >= r.cfg.MaxCompressionDepth {
			return Packet{}, parseError(start, ErrNestedCompression)
		}
		children, err := r.expandCompressed(body, depth+1)
		if err != nil {
			return Packet{}, parseError(start, err)
		}
		p.Children = children
	}
	return p, nil
}

func isSupportedTag(tag Tag) bool {
	switch tag {
	case TagSignature, TagPublicKey, TagCompressedData,
		TagSymmetricEncryptedData, TagLiteralData, TagUserID,
		TagPublicSubkey, TagSEIPD, TagMDC:
		return true
	default:
		return false
	}
}

func (r *packetReader) readNewBody(tag Tag) ([]byte, bool, error) {
	first, err := r.readLengthOctet()
	if err != nil {
		return nil, false, err
	}
	return r.readNewBodyFrom(tag, first)
}

func (r *packetReader) readLengthOctet() (byte, error) {
	var b [1]byte
	if err := r.readFull(b[:]); err != nil {
		if err == io.EOF {
			return 0, ErrTruncated
		}
		return 0, err
	}
	return b[0], nil
}

func (r *packetReader) readNewBodyFrom(tag Tag, first byte) ([]byte, bool, error) {
	switch {
	case first < 192:
		body, err := r.readBody(uint64(first))
		return body, false, err
	case first < 224:
		second, err := r.readLengthOctet()
		if err != nil {
			return nil, false, err
		}
		n := uint64(first-192)<<8 + uint64(second) + 192
		body, err := r.readBody(n)
		return body, false, err
	case first == 255:
		var buf [4]byte
		if err := r.readFull(buf[:]); err != nil {
			if err == io.EOF {
				return nil, false, ErrTruncated
			}
			return nil, false, err
		}
		n := uint64(binary.BigEndian.Uint32(buf[:]))
		body, err := r.readBody(n)
		return body, false, err
	default:
		if !allowsPartialBodyLength(tag) {
			return nil, false, fmt.Errorf("%w: partial body length forbidden for tag %d", ErrInvalidPacket, tag)
		}
		exp := uint(first & 0x1f)
		if exp > 30 {
			return nil, false, fmt.Errorf("%w: invalid partial length exponent %d", ErrInvalidPacket, exp)
		}
		chunkSize := uint64(1) << exp
		var out []byte
		for {
			if uint64(len(out))+chunkSize > r.cfg.MaxPacketSize {
				return nil, false, ErrPacketTooLarge
			}
			chunk, err := r.readBody(chunkSize)
			if err != nil {
				return nil, false, err
			}
			out = append(out, chunk...)
			next, err := r.readLengthOctet()
			if err != nil {
				if err == ErrTruncated {
					return nil, false, ErrTruncated
				}
				return nil, false, err
			}
			if next < 192 || next == 255 {
				// The final segment uses the ordinary length encoding. 255 is
				// a four-octet definite length, not another partial chunk.
				var finalLen uint64
				if next == 255 {
					var buf [4]byte
					if err := r.readFull(buf[:]); err != nil {
						if err == io.EOF {
							return nil, false, ErrTruncated
						}
						return nil, false, err
					}
					finalLen = uint64(binary.BigEndian.Uint32(buf[:]))
				} else {
					finalLen = uint64(next)
				}
				if uint64(len(out))+finalLen > r.cfg.MaxPacketSize {
					return nil, false, ErrPacketTooLarge
				}
				final, err := r.readBody(finalLen)
				if err != nil {
					return nil, false, err
				}
				out = append(out, final...)
				return out, true, nil
			}
			if next < 224 {
				var buf [1]byte
				if err := r.readFull(buf[:]); err != nil {
					if err == io.EOF {
						return nil, false, ErrTruncated
					}
					return nil, false, err
				}
				finalLen := uint64(next-192)<<8 + uint64(buf[0]) + 192
				if uint64(len(out))+finalLen > r.cfg.MaxPacketSize {
					return nil, false, ErrPacketTooLarge
				}
				final, err := r.readBody(finalLen)
				if err != nil {
					return nil, false, err
				}
				out = append(out, final...)
				return out, true, nil
			}
			// Another partial chunk.
			exp = uint(next & 0x1f)
			if exp > 30 {
				return nil, false, fmt.Errorf("%w: invalid partial length exponent %d", ErrInvalidPacket, exp)
			}
			chunkSize = uint64(1) << exp
		}
	}
}

func (r *packetReader) readOldBody(lengthType byte) ([]byte, error) {
	switch lengthType {
	case 0:
		var l [1]byte
		if err := r.readFull(l[:]); err != nil {
			if err == io.EOF {
				return nil, ErrTruncated
			}
			return nil, err
		}
		return r.readBody(uint64(l[0]))
	case 1:
		var buf [2]byte
		if err := r.readFull(buf[:]); err != nil {
			if err == io.EOF {
				return nil, ErrTruncated
			}
			return nil, err
		}
		return r.readBody(uint64(binary.BigEndian.Uint16(buf[:])))
	case 2:
		var buf [4]byte
		if err := r.readFull(buf[:]); err != nil {
			if err == io.EOF {
				return nil, ErrTruncated
			}
			return nil, err
		}
		return r.readBody(uint64(binary.BigEndian.Uint32(buf[:])))
	default:
		// The old indeterminate length form consumes the rest of the stream.
		data, err := r.readCapped(r.cfg.MaxPacketSize)
		if err != nil {
			return nil, err
		}
		return data, nil
	}
}

func allowsPartialBodyLength(tag Tag) bool {
	switch tag {
	case TagLiteralData, TagCompressedData, TagSEIPD, TagSymmetricEncryptedData:
		return true
	default:
		return false
	}
}

func (r *packetReader) readBody(n uint64) ([]byte, error) {
	if n > r.cfg.MaxPacketSize {
		return nil, ErrPacketTooLarge
	}
	if n > uint64(maxInt()) {
		return nil, ErrPacketTooLarge
	}
	if r.offset+int64(n) > int64(r.cfg.MaxMessageSize) {
		return nil, ErrMessageTooLarge
	}
	buf := make([]byte, int(n))
	if n == 0 {
		return buf, nil
	}
	if err := r.readFull(buf); err != nil {
		if err == io.EOF || err == io.ErrUnexpectedEOF {
			return nil, ErrTruncated
		}
		return nil, err
	}
	return buf, nil
}

func (r *packetReader) readCapped(limit uint64) ([]byte, error) {
	var buf [32 << 10]byte
	var out []byte
	for {
		n, err := r.r.Read(buf[:])
		if n > 0 {
			r.offset += int64(n)
			if r.offset > int64(r.cfg.MaxMessageSize) {
				return nil, ErrMessageTooLarge
			}
			if uint64(len(out))+uint64(n) > limit {
				return nil, ErrPacketTooLarge
			}
			out = append(out, buf[:n]...)
		}
		if err == io.EOF {
			return out, nil
		}
		if err != nil {
			return nil, err
		}
	}
}

func (r *packetReader) readFull(buf []byte) error {
	n, err := io.ReadFull(r.r, buf)
	r.offset += int64(n)
	if r.offset > int64(r.cfg.MaxMessageSize) {
		return ErrMessageTooLarge
	}
	return err
}

func validatePacketBody(tag Tag, body []byte) error {
	switch tag {
	case TagPublicKey, TagPublicSubkey:
		if len(body) < 6 {
			return fmt.Errorf("%w: key packet too short", ErrInvalidPublicKey)
		}
		if body[0] != 4 && body[0] != 6 {
			return fmt.Errorf("%w: key version %d", ErrInvalidPublicKey, body[0])
		}
		if _, err := parsePublicKeyBody(body); err != nil {
			return err
		}
	case TagSignature:
		if len(body) < 6 {
			return fmt.Errorf("%w: signature packet too short", ErrInvalidSignature)
		}
		if body[0] != 4 && body[0] != 6 {
			return fmt.Errorf("%w: version %d", ErrUnsupportedSignatureVersion, body[0])
		}
		if _, err := ParseSignature(body); err != nil {
			return err
		}
	case TagSEIPD:
		if len(body) < 2 {
			return fmt.Errorf("%w: SEIPD too short", ErrInvalidPacket)
		}
		if body[0] != 1 {
			return fmt.Errorf("%w: %d", ErrUnsupportedSEIPDVersion, body[0])
		}
	case TagLiteralData:
		if len(body) < 6 {
			return fmt.Errorf("%w: literal data too short", ErrInvalidPacket)
		}
		nameLen := int(body[1])
		if 2+nameLen+4 > len(body) {
			return fmt.Errorf("%w: literal data truncated", ErrTruncated)
		}
		if _, err := ParseLiteralData(Packet{Tag: TagLiteralData, Body: body}); err != nil {
			return err
		}
	case TagUserID:
		// User IDs are arbitrary byte strings. Their UTF-8 validity is a
		// policy decision at a higher layer.
	case TagCompressedData:
		if len(body) < 1 {
			return fmt.Errorf("%w: compressed packet has no algorithm", ErrInvalidPacket)
		}
	case TagMDC:
		if len(body) != 20 {
			return fmt.Errorf("%w: MDC length %d", ErrInvalidPacket, len(body))
		}
	}
	return nil
}

func (r *packetReader) expandCompressed(body []byte, depth int) ([]Packet, error) {
	if len(body) < 1 {
		return nil, fmt.Errorf("%w: compressed packet has no algorithm", ErrInvalidPacket)
	}
	alg := body[0]
	src := bytes.NewReader(body[1:])
	var reader io.ReadCloser
	switch alg {
	case 0:
		reader = io.NopCloser(src)
	case 1:
		reader = flate.NewReader(src)
	case 2:
		zr, err := zlib.NewReader(src)
		if err != nil {
			if errors.Is(err, io.ErrUnexpectedEOF) || errors.Is(err, io.EOF) {
				return nil, ErrTruncated
			}
			return nil, fmt.Errorf("%w: %v", ErrInvalidPacket, err)
		}
		reader = zr
	case 3:
		reader = io.NopCloser(bzip2.NewReader(src))
	default:
		return nil, fmt.Errorf("%w: %d", ErrUnsupportedCompression, alg)
	}
	defer reader.Close()

	out, err := readAllCapped(reader, r.cfg.MaxCompressedSize)
	if err != nil {
		return nil, err
	}
	inner := &packetReader{
		r:   bytes.NewReader(out),
		cfg: r.cfg,
	}
	children, err := inner.readAll(depth)
	if err != nil {
		return nil, err
	}
	return children, nil
}

func readAllCapped(r io.Reader, max uint64) ([]byte, error) {
	if max == 0 {
		return nil, ErrCompressionBomb
	}
	limited := io.LimitReader(r, int64(max)+1)
	data, err := io.ReadAll(limited)
	if err != nil {
		if errors.Is(err, io.ErrUnexpectedEOF) || errors.Is(err, io.EOF) {
			return nil, ErrTruncated
		}
		return nil, fmt.Errorf("%w: %v", ErrInvalidPacket, err)
	}
	if uint64(len(data)) > max {
		return nil, ErrCompressionBomb
	}
	return data, nil
}

func maxInt() int {
	return int(^uint(0) >> 1)
}
