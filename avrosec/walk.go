package avrosec

import "fmt"

// maxWalkDepthHard is a defense-in-depth recursion cap for the boundary
// walker. Compiled schemas accepted for walking are already acyclic and
// depth-limited, so this only guards against compiler edge cases.
const maxWalkDepthHard = 4096

// fieldError carries the precise finding code and the body-relative offset
// where a variable-length boundary was violated.
type fieldError struct {
	code    Code
	offset  int
	message string
}

func (e *fieldError) Error() string { return e.message }

func boundaryError(code Code, offset int, format string, args ...any) error {
	return &fieldError{code: code, offset: offset, message: fmt.Sprintf(format, args...)}
}

// bodyWalker walks an Avro binary-encoded record stream with strict bounds.
// Every read goes through the bounded cursor; recursion depth and total
// operation count are capped to prevent amplification attacks.
type bodyWalker struct {
	cur   *cursor
	opts  Options
	steps int
	depth int
}

// inspectRecordStream checks up to sampleLimit declared records against the
// schema. It returns the number of records actually walked and any boundary
// finding. When the declared count is at most the sample limit the whole
// stream is walked and must consume the body exactly.
func inspectRecordStream(opts Options, root *Node, body []byte, baseOffset int64, blockIdx int, declaredCount int64) (int64, []Finding) {
	limit := int64(opts.MaxSampleRecords)
	sampled := declaredCount
	if sampled > limit {
		sampled = limit
	}
	if sampled < 0 {
		sampled = 0
	}

	w := &bodyWalker{cur: &cursor{buf: body}, opts: opts}
	for i := int64(0); i < sampled; i++ {
		if err := w.walk(root); err != nil {
			return i, []Finding{toBoundaryFinding(err, baseOffset, blockIdx)}
		}
	}

	if declaredCount >= 0 && declaredCount <= limit && w.cur.pos != len(body) {
		f := newFinding(CodeFieldBoundary, SeverityBlock,
			fmt.Sprintf("block %d: %d declared record(s) leave %d unconsumed body byte(s)",
				blockIdx, declaredCount, len(body)-w.cur.pos))
		f.Block = blockIdx
		if baseOffset >= 0 {
			f.Offset = baseOffset + int64(w.cur.pos)
		}
		return sampled, []Finding{f}
	}
	return sampled, nil
}

func toBoundaryFinding(err error, baseOffset int64, blockIdx int) Finding {
	if fe, ok := err.(*fieldError); ok {
		f := newFinding(fe.code, SeverityBlock, fe.message)
		f.Block = blockIdx
		if baseOffset >= 0 {
			f.Offset = baseOffset + int64(fe.offset)
		}
		return f
	}
	f := newFinding(CodeFieldBoundary, SeverityBlock, err.Error())
	f.Block = blockIdx
	return f
}

func (w *bodyWalker) fail(code Code, format string, args ...any) error {
	return boundaryError(code, w.cur.pos, format, args...)
}

// classifyCursorError maps a low-level cursor/varint failure to a scanner code.
func classifyCursorError(err error) Code {
	switch err {
	case ErrVarintTruncated:
		return CodeVarintTruncated
	case ErrVarintTooLong:
		return CodeVarintTooLong
	case ErrVarintOverflow:
		return CodeVarintOverflow
	case ErrInvalidUTF8:
		return CodeInvalidUTF8
	case ErrNegativeLength, ErrShortBuffer:
		return CodeFieldBoundary
	default:
		return CodeFieldBoundary
	}
}

func (w *bodyWalker) walk(n *Node) error {
	if n == nil {
		return w.fail(CodeFieldBoundary, "internal error: nil schema node")
	}
	w.steps++
	if w.steps > w.opts.MaxDecodeSteps {
		return w.fail(CodeDecodeBudget,
			"decode operation budget %d exceeded (possible amplification payload)",
			w.opts.MaxDecodeSteps)
	}
	w.depth++
	if w.depth > maxWalkDepthHard {
		return w.fail(CodeSchemaDepthExceeded, "walker recursion depth exceeds hard limit %d", maxWalkDepthHard)
	}
	defer func() { w.depth-- }()

	switch n.Kind {
	case KindNull:
		// null encodes as zero bytes.
		return nil

	case KindBoolean:
		if _, err := w.cur.readByte(); err != nil {
			return w.fail(CodeFieldBoundary, "boolean needs 1 byte at body offset %d: %v", w.cur.pos, err)
		}
		return nil

	case KindInt, KindLong:
		if _, err := w.cur.long(); err != nil {
			return w.fail(classifyCursorError(err), "%s varint at body offset %d: %v",
				primitiveNames[n.Kind], w.cur.pos, err)
		}
		return nil

	case KindFloat:
		return w.walkFixedWidth(4, "float")

	case KindDouble:
		return w.walkFixedWidth(8, "double")

	case KindBytes:
		if _, err := w.cur.readLengthPrefixedBytes(); err != nil {
			return w.fail(classifyCursorError(err), "bytes length/body at body offset %d: %v",
				w.cur.pos, err)
		}
		return nil

	case KindString:
		if _, err := w.cur.readString(); err != nil {
			return w.fail(classifyCursorError(err), "string length/body at body offset %d: %v",
				w.cur.pos, err)
		}
		return nil

	case KindFixed:
		if n.Size < 0 {
			return w.fail(CodeSchemaUnsupported, "fixed %q has negative size %d", n.Name, n.Size)
		}
		return w.walkFixedWidth(int(n.Size), "fixed "+n.Name)

	case KindEnum:
		index, err := w.cur.long()
		if err != nil {
			return w.fail(classifyCursorError(err), "enum symbol index at body offset %d: %v", w.cur.pos, err)
		}
		if index < 0 || int(index) >= len(n.Symbols) {
			return w.fail(CodeEnumSymbolIndex,
				"enum %q symbol index %d out of range [0,%d) at body offset %d",
				n.Name, index, len(n.Symbols), w.cur.pos)
		}
		return nil

	case KindRecord:
		for _, field := range n.Fields {
			if err := w.walk(field.Type); err != nil {
				return err
			}
		}
		return nil

	case KindArray:
		return w.walkBlocks(n.Items, false)

	case KindMap:
		return w.walkBlocks(n.Values, true)

	case KindUnion:
		index, err := w.cur.long()
		if err != nil {
			return w.fail(classifyCursorError(err), "union branch index at body offset %d: %v", w.cur.pos, err)
		}
		if index < 0 || int(index) >= len(n.Branches) {
			return w.fail(CodeUnionBranchIndex,
				"union branch index %d out of range [0,%d) at body offset %d",
				index, len(n.Branches), w.cur.pos)
		}
		return w.walk(n.Branches[int(index)])

	case KindRef:
		if n.Target == nil {
			return w.fail(CodeSchemaUnsupported, "unresolved schema reference %q", n.Name)
		}
		return w.walk(n.Target)

	case KindUnknown:
		return w.fail(CodeSchemaUnsupported, "cannot walk unknown schema node at %s", n.Path)

	default:
		return w.fail(CodeSchemaUnsupported, "unsupported schema kind %d", n.Kind)
	}
}

func (w *bodyWalker) walkFixedWidth(width int, typeName string) error {
	if width > w.cur.remaining() {
		return w.fail(CodeFieldBoundary, "%s needs %d bytes but only %d remain at body offset %d",
			typeName, width, w.cur.remaining(), w.cur.pos)
	}
	w.cur.pos += width
	return nil
}

// walkBlocks decodes Avro array/map block framing. Positive counts introduce
// that many elements; zero terminates the sequence. Negative counts follow
// the extended blocked encoding: |count| elements are packed into a following
// length-prefixed block, which is walked with a bounded sub-cursor.
func (w *bodyWalker) walkBlocks(element *Node, isMap bool) error {
	for {
		count, err := w.cur.long()
		if err != nil {
			what := "array"
			if isMap {
				what = "map"
			}
			return w.fail(classifyCursorError(err), "%s block count at body offset %d: %v",
				what, w.cur.pos, err)
		}
		if count == 0 {
			return nil
		}
		if count < 0 {
			return w.walkNegativeBlock(element, isMap, -count)
		}
		for i := int64(0); i < count; i++ {
			if isMap {
				if _, err := w.cur.readString(); err != nil {
					return w.fail(classifyCursorError(err), "map key at body offset %d: %v", w.cur.pos, err)
				}
			}
			if err := w.walk(element); err != nil {
				return err
			}
		}
	}
}

// walkNegativeBlock handles the extended blocked encoding where a negative
// block count is followed by a long byte size and then the packed elements.
// The packed bytes are walked through a bounded sub-cursor so boundaries
// inside the block are still enforced.
func (w *bodyWalker) walkNegativeBlock(element *Node, isMap bool, count int64) error {
	blockSize, err := w.cur.long()
	if err != nil {
		return w.fail(classifyCursorError(err),
			"negative-count block size at body offset %d: %v", w.cur.pos, err)
	}
	if blockSize < 0 {
		return w.fail(CodeFieldBoundary, "negative blocked-encoding size %d at body offset %d",
			blockSize, w.cur.pos)
	}
	block, err := w.cur.readExact(blockSize)
	if err != nil {
		return w.fail(CodeFieldBoundary,
			"blocked segment of %d bytes exceeds body at offset %d: %v",
			blockSize, w.cur.pos, err)
	}
	sub := &bodyWalker{cur: &cursor{buf: block}, opts: w.opts, steps: w.steps, depth: w.depth}
	for i := int64(0); i < count; i++ {
		if isMap {
			if _, err := sub.cur.readString(); err != nil {
				return w.fail(classifyCursorError(err), "map key in blocked segment: %v", err)
			}
		}
		if err := sub.walk(element); err != nil {
			return err
		}
	}
	w.steps = sub.steps
	if sub.cur.pos != len(block) {
		return w.fail(CodeFieldBoundary,
			"blocked segment has %d unconsumed byte(s) after %d element(s)",
			len(block)-sub.cur.pos, count)
	}
	return nil
}
