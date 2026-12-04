package nar

import (
	"bytes"
	"encoding/binary"
	"errors"
	"io"
	"math"
)

// narMagic is the fixed first string of every NAR stream.
const narMagic = "nix-archive-1"

// parser implements the strict recursive-descent parser for the NAR wire
// grammar documented by the Nix reference manual:
//
//	archive ::= str("nix-archive-1") node
//	node    ::= str("(") str("type") inner str(")")
//	inner   ::= str("directory") { entry }
//	          | str("regular") [ str("executable") str("") ]
//	            str("contents") str(payload)
//	          | str("symlink") str("target") str(target)
//	entry   ::= str("entry") str("(") str("name") str(name)
//	            str("node") node str(")")
//	str(s)  ::= u64le(len(s)) ++ s ++ zeroPad8(len(s))
//
// The parser is streaming: syntactic strings are bounded by Options and
// buffered, while file contents are consumed in fixed-size chunks and never
// retained.
type parser struct {
	r       io.Reader
	opts    Options
	offset  int64
	maxMeta uint64
}

func newParser(r io.Reader, opts Options) *parser {
	opts = opts.withDefaults()
	return &parser{
		r:       r,
		opts:    opts,
		maxMeta: uint64(opts.MaxMetaString),
	}
}

// parseArchive validates the whole stream and returns the security report.
func (p *parser) parseArchive() (*Report, error) {
	magic, magicOff, err := p.readString()
	if err != nil {
		return nil, err
	}
	if magic != narMagic {
		return nil, newViolation(CodeMagic, magicOff, "",
			"invalid NAR magic %q; expected %q", magic, narMagic)
	}

	root, err := p.parseNode("", "")
	if err != nil {
		return nil, err
	}

	// A NAR stream contains exactly one root node. Any byte after its closing
	// marker is trailing garbage and must be rejected.
	var tail [1]byte
	tailN, err := p.readFull(tail[:])
	if err == nil {
		return nil, newViolation(CodeTrailing, p.offset-int64(tailN), root.Path,
			"unexpected %d trailing byte(s) after root node; first byte 0x%02x", tailN, tail[0])
	}
	var violation *Violation
	if errors.As(err, &violation) {
		return nil, err
	}
	if !errors.Is(err, io.EOF) {
		return nil, newViolation(CodeIO, p.offset, root.Path, "reading stream tail: %v", err)
	}

	if err := validateTree(root, p.opts); err != nil {
		return nil, err
	}
	return buildReport(root, p.offset), nil
}

// readFull fills buf exactly, tracking the absolute stream offset. Any
// configured total-size limit is enforced here.
func (p *parser) readFull(buf []byte) (int, error) {
	n, err := io.ReadFull(p.r, buf)
	p.offset += int64(n)
	if p.opts.MaxArchiveBytes > 0 && p.offset > p.opts.MaxArchiveBytes {
		return n, newViolation(CodeLimit, p.offset, "",
			"archive exceeds MaxArchiveBytes limit of %d bytes", p.opts.MaxArchiveBytes)
	}
	return n, err
}

// readU64 reads one little-endian uint64 length prefix.
func (p *parser) readU64() (uint64, int64, error) {
	start := p.offset
	var prefix [8]byte
	if _, err := p.readFull(prefix[:]); err != nil {
		var violation *Violation
		if errors.As(err, &violation) {
			return 0, start, err
		}
		if errors.Is(err, io.EOF) || errors.Is(err, io.ErrUnexpectedEOF) {
			return 0, start, newViolation(CodeTruncated, start, "",
				"truncated 64-bit length prefix")
		}
		return 0, start, newViolation(CodeIO, start, "", "reading length prefix: %v", err)
	}
	return binary.LittleEndian.Uint64(prefix[:]), start, nil
}

// readString reads one framed NAR string record: u64le length, raw bytes and
// zero padding to an 8-byte boundary. The returned offset is the start of
// the length prefix.
func (p *parser) readString() (string, int64, error) {
	length, start, err := p.readU64()
	if err != nil {
		return "", start, err
	}
	if length > math.MaxInt64 {
		return "", start, newViolation(CodeLengthOverflow, start, "",
			"string length %d exceeds the signed 64-bit address space; refusing to allocate or advance", length)
	}
	if length > p.maxMeta {
		return "", start, newViolation(CodeLimit, start, "",
			"string length %d exceeds MaxMetaString limit of %d", length, p.maxMeta)
	}

	payload := make([]byte, int(length))
	if length > 0 {
		if _, err := p.readFull(payload); err != nil {
			return "", start, p.translateReadError(err, "string payload")
		}
	}

	pad := alignmentPadding(length)
	if pad > 0 {
		padStart := p.offset
		var padding [8]byte
		if _, err := p.readFull(padding[:pad]); err != nil {
			return "", start, p.translateReadError(err, "alignment padding")
		}
		for i := 0; i < pad; i++ {
			if padding[i] != 0 {
				return "", start, newViolation(CodePadding, padStart+int64(i), "",
					"non-zero alignment padding byte 0x%02x in string record at offset %d", padding[i], padStart)
			}
		}
	}
	return string(payload), start, nil
}

// readContent consumes a file-contents string record without buffering the
// payload. It returns the declared content length after verifying that all
// content bytes and the zero padding are present.
func (p *parser) readContent() (int64, error) {
	length, start, err := p.readU64()
	if err != nil {
		return 0, err
	}
	if length > math.MaxInt64 {
		return 0, newViolation(CodeLengthOverflow, start, "",
			"contents length %d exceeds the signed 64-bit address space", length)
	}

	var chunk [64 << 10]byte
	remaining := length
	for remaining > 0 {
		want := remaining
		if want > uint64(len(chunk)) {
			want = uint64(len(chunk))
		}
		if _, err := p.readFull(chunk[:int(want)]); err != nil {
			return 0, p.translateReadError(err, "file contents")
		}
		remaining -= want
	}

	pad := alignmentPadding(length)
	if pad > 0 {
		padStart := p.offset
		var padding [8]byte
		if _, err := p.readFull(padding[:pad]); err != nil {
			return 0, p.translateReadError(err, "contents alignment padding")
		}
		for i := 0; i < pad; i++ {
			if padding[i] != 0 {
				return 0, newViolation(CodePadding, padStart+int64(i), "",
					"non-zero alignment padding byte 0x%02x after file contents", padding[i])
			}
		}
	}
	return int64(length), nil
}

func (p *parser) translateReadError(err error, what string) error {
	if err == nil {
		return nil
	}
	var violation *Violation
	if errors.As(err, &violation) {
		return err
	}
	if errors.Is(err, io.EOF) || errors.Is(err, io.ErrUnexpectedEOF) {
		return newViolation(CodeTruncated, p.offset, "",
			"truncated stream while reading %s", what)
	}
	return newViolation(CodeIO, p.offset, "", "reading %s: %v", what, err)
}

// expectMarker reads one string record and requires it to equal want.
func (p *parser) expectMarker(want string) error {
	got, offset, err := p.readString()
	if err != nil {
		return err
	}
	if got != want {
		return newViolation(CodeSyntax, offset, "",
			"expected fixed NAR marker %q but found %q", want, got)
	}
	return nil
}

// parseNode parses one node starting at its opening "(" marker. name is the
// entry name supplied by the parent directory (empty for the root).
func (p *parser) parseNode(parentPath, name string) (*Node, error) {
	nodeOffset := p.offset
	if err := p.expectMarker("("); err != nil {
		return nil, err
	}
	if err := p.expectMarker("type"); err != nil {
		return nil, err
	}
	typeName, typeOffset, err := p.readString()
	if err != nil {
		return nil, err
	}

	node := &Node{
		Name:   name,
		Path:   joinArchivePath(parentPath, name),
		Offset: nodeOffset,
	}

	switch NodeKind(typeName) {
	case KindDirectory:
		node.Kind = KindDirectory
		// The directory body loop consumes the node-closing ")" marker itself
		// because that marker is also the end-of-entries lookahead token.
		if err := p.parseDirectoryBody(node); err != nil {
			return nil, err
		}
	case KindRegular:
		node.Kind = KindRegular
		if err := p.parseRegularBody(node); err != nil {
			return nil, err
		}
		if err := p.expectMarker(")"); err != nil {
			return nil, err
		}
	case KindSymlink:
		node.Kind = KindSymlink
		if err := p.parseSymlinkBody(node); err != nil {
			return nil, err
		}
		if err := p.expectMarker(")"); err != nil {
			return nil, err
		}
	default:
		return nil, newViolation(CodeSyntax, typeOffset, node.Path,
			"unknown node type %q; expected directory, regular or symlink", typeName)
	}
	return node, nil
}

// parseDirectoryBody parses the entry* body of a directory node and consumes
// the node-closing ")" marker that terminates the entry sequence.
func (p *parser) parseDirectoryBody(dir *Node) error {
	for {
		token, tokenOffset, err := p.readString()
		if err != nil {
			return err
		}
		if token == ")" {
			return nil
		}
		if token != "entry" {
			return newViolation(CodeSyntax, tokenOffset, dir.Path,
				"expected entry marker %q or directory closing %q, found %q", "entry", ")", token)
		}

		if err := p.expectMarker("("); err != nil {
			return err
		}
		if err := p.expectMarker("name"); err != nil {
			return err
		}
		entryName, nameOffset, err := p.readString()
		if err != nil {
			return err
		}
		if err := validateEntryName(entryName, nameOffset, dir.Path); err != nil {
			return err
		}
		if len(dir.Entries) > 0 {
			previous := dir.Entries[len(dir.Entries)-1].Name
			switch compareBytes(previous, entryName) {
			case 0:
				return newViolation(CodeDuplicate, nameOffset, dir.Path,
					"duplicate directory entry name %q", entryName)
			case 1:
				return newViolation(CodeOrder, nameOffset, dir.Path,
					"directory entry names are not strictly increasing in byte order: %q appears after %q",
					entryName, previous)
			}
		}

		if err := p.expectMarker("node"); err != nil {
			return err
		}
		child, err := p.parseNode(dir.Path, entryName)
		if err != nil {
			return err
		}
		if err := p.expectMarker(")"); err != nil {
			return err
		}
		dir.Entries = append(dir.Entries, child)
	}
}

// parseRegularBody parses the regular-file body after the type marker.
func (p *parser) parseRegularBody(node *Node) error {
	key, keyOffset, err := p.readString()
	if err != nil {
		return err
	}
	if key == "executable" {
		value, valueOffset, err := p.readString()
		if err != nil {
			return err
		}
		if value != "" {
			return newViolation(CodeSyntax, valueOffset, node.Path,
				"executable marker must be followed by the empty string, found %q", value)
		}
		node.Executable = true
		key, keyOffset, err = p.readString()
		if err != nil {
			return err
		}
	}
	if key != "contents" {
		return newViolation(CodeSyntax, keyOffset, node.Path,
			"expected %q marker before file contents, found %q", "contents", key)
	}

	size, err := p.readContent()
	if err != nil {
		return err
	}
	node.Size = size
	return nil
}

// parseSymlinkBody parses the symlink body after the type marker.
func (p *parser) parseSymlinkBody(node *Node) error {
	if err := p.expectMarker("target"); err != nil {
		return err
	}
	target, targetOffset, err := p.readString()
	if err != nil {
		return err
	}
	node.Target = target
	node.TargetOffset = targetOffset
	return nil
}

// alignmentPadding returns the number of zero bytes needed to pad a record
// of length n to an 8-byte boundary.
func alignmentPadding(n uint64) int {
	return int((8 - n%8) % 8)
}

func joinArchivePath(parent, name string) string {
	if parent == "" {
		return name
	}
	return parent + "/" + name
}

// compareBytes compares strings as raw byte sequences (Go string comparison
// is byte-wise). Returns -1, 0 or 1 like bytes.Compare.
func compareBytes(a, b string) int {
	return bytes.Compare([]byte(a), []byte(b))
}
