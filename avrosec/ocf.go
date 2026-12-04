package avrosec

import (
	"bytes"
	"compress/zlib"
	"errors"
	"fmt"
	"io"
)

// SyncSize is the fixed 16-byte OCF sync marker length.
const SyncSize = 16

// MagicPrefix is the mandatory OCF file magic: 'O' 'b' 'j' 0x01.
var MagicPrefix = []byte{'O', 'b', 'j', 0x01}

// Header is the parsed OCF file header.
type Header struct {
	// Metadata maps metadata keys (e.g. avro.schema, avro.codec) to raw
	// byte values.
	Metadata map[string][]byte
	// Sync is the 16-byte header sync marker every block must repeat.
	Sync []byte
	// End is the file offset of the first block header.
	End int
}

// parseHeader validates the magic and decodes the metadata map. Any failure
// is returned as one or more Findings; on fatal framing failure the returned
// Header may be nil or incomplete and callers must not scan blocks.
func parseHeader(data []byte, opts Options) (*Header, []Finding) {
	if len(data) < len(MagicPrefix) || !bytes.Equal(data[:len(MagicPrefix)], MagicPrefix) {
		f := newFinding(CodeBadMagic, SeverityBlock,
			fmt.Sprintf("missing or invalid Avro OCF magic %q (got %d bytes)",
				"Obj\x01", len(data)))
		f.Offset = 0
		return nil, []Finding{f}
	}

	header := &Header{Metadata: map[string][]byte{}}
	c := &cursor{buf: data, pos: len(MagicPrefix)}
	totalEntries := 0

	for {
		blockCount, err := c.long()
		if err != nil {
			f := newFinding(varintCode(err), SeverityBlock,
				fmt.Sprintf("metadata map block count at offset %d: %v", c.pos, err))
			f.Offset = int64(c.pos)
			return header, []Finding{f}
		}
		if blockCount == 0 {
			break
		}
		if blockCount < 0 {
			f := newFinding(CodeMetadataMapInvalid, SeverityBlock,
				fmt.Sprintf("metadata map block count must be non-negative, got %d at offset %d",
					blockCount, c.pos))
			f.Offset = int64(c.pos)
			return header, []Finding{f}
		}
		if blockCount > int64(opts.MaxMetadataEntries) {
			f := newFinding(CodeMetadataEntryLimit, SeverityBlock,
				fmt.Sprintf("metadata map block declares %d entries, limit %d",
					blockCount, opts.MaxMetadataEntries))
			f.Offset = int64(c.pos)
			return header, []Finding{f}
		}

		for i := int64(0); i < blockCount; i++ {
			key, err := c.readString()
			if err != nil {
				f := newFinding(headerValueCode(err), SeverityBlock,
					fmt.Sprintf("metadata key #%d at offset %d: %v", totalEntries, c.pos, err))
				f.Path = "metadata"
				f.Offset = int64(c.pos)
				return header, []Finding{f}
			}
			value, err := c.readLengthPrefixedBytes()
			if err != nil {
				f := newFinding(headerValueCode(err), SeverityBlock,
					fmt.Sprintf("metadata value for key %q at offset %d: %v", key, c.pos, err))
				f.Path = "metadata." + key
				f.Offset = int64(c.pos)
				return header, []Finding{f}
			}
			if _, exists := header.Metadata[key]; exists {
				f := newFinding(CodeMetadataMapInvalid, SeverityBlock,
					fmt.Sprintf("duplicate metadata map key %q", key))
				f.Path = "metadata." + key
				return header, []Finding{f}
			}
			header.Metadata[key] = append([]byte(nil), value...)
			totalEntries++
			if totalEntries > opts.MaxMetadataEntries {
				f := newFinding(CodeMetadataEntryLimit, SeverityBlock,
					fmt.Sprintf("metadata map contains more than %d entries", opts.MaxMetadataEntries))
				f.Path = "metadata"
				return header, []Finding{f}
			}
		}
	}

	if c.remaining() < SyncSize {
		f := newFinding(CodeSyncMarkerTruncated, SeverityBlock,
			fmt.Sprintf("header sync marker requires %d bytes, %d remain at offset %d",
				SyncSize, c.remaining(), c.pos))
		f.Offset = int64(c.pos)
		return header, []Finding{f}
	}
	header.Sync = append([]byte(nil), c.buf[c.pos:c.pos+SyncSize]...)
	c.pos += SyncSize
	header.End = c.pos
	return header, nil
}

func varintCode(err error) Code {
	switch err {
	case ErrVarintTooLong:
		return CodeVarintTooLong
	case ErrVarintOverflow:
		return CodeVarintOverflow
	case ErrVarintTruncated:
		return CodeVarintTruncated
	default:
		return CodeVarintTruncated
	}
}

func headerValueCode(err error) Code {
	switch err {
	case ErrVarintTooLong:
		return CodeVarintTooLong
	case ErrVarintOverflow:
		return CodeVarintOverflow
	case ErrVarintTruncated:
		return CodeVarintTruncated
	case ErrInvalidUTF8:
		return CodeMetadataMapInvalid
	default:
		return CodeHeaderTruncated
	}
}

// scanBlocks walks every OCF block using the authoritative length framing
// (never sync-scanning), verifies counts/sizes/bounds and the trailing sync
// marker, and runs the bounded variable-length boundary inspection for
// null/deflate codecs.
func scanBlocks(data []byte, header *Header, opts Options, schema *SchemaInfo, codec string) ([]BlockReport, []Finding) {
	var blocks []BlockReport
	var findings []Finding
	pos := header.End
	index := 0

	for pos < len(data) {
		report := BlockReport{Index: index, HeaderOffset: int64(pos)}
		framer := &cursor{buf: data, pos: pos}

		count, err := framer.long()
		if err != nil {
			f := newFinding(varintCode(err), SeverityBlock,
				fmt.Sprintf("block %d record count varint at offset %d: %v", index, framer.pos, err))
			f.Block = index
			f.Offset = int64(framer.pos)
			return blocks, append(findings, f)
		}
		report.Count = count

		size, err := framer.long()
		if err != nil {
			f := newFinding(varintCode(err), SeverityBlock,
				fmt.Sprintf("block %d body size varint at offset %d: %v", index, framer.pos, err))
			f.Block = index
			f.Offset = int64(framer.pos)
			return blocks, append(findings, f)
		}
		report.Size = size

		bodyStart := framer.pos
		report.BodyOffset = int64(bodyStart)

		if count < 0 {
			f := newFinding(CodeBlockCountInvalid, SeverityBlock,
				fmt.Sprintf("block %d record count is negative: %d", index, count))
			f.Block = index
			f.Offset = int64(pos)
			findings = append(findings, f)
		}
		if size < 0 {
			f := newFinding(CodeBlockSizeInvalid, SeverityBlock,
				fmt.Sprintf("block %d compressed body size is negative: %d", index, size))
			f.Block = index
			f.Offset = int64(bodyStart)
			blocks = append(blocks, report)
			findings = append(findings, f)
			return blocks, findings
		}

		bodyEnd := int64(bodyStart) + size
		syncEnd := bodyEnd + SyncSize
		if bodyEnd > int64(len(data)) || syncEnd > int64(len(data)) {
			f := newFinding(CodeBlockTruncated, SeverityBlock,
				fmt.Sprintf("block %d framing exceeds file: body at %d size %d plus %d sync bytes needs end offset %d, file length %d",
					index, bodyStart, size, SyncSize, syncEnd, len(data)))
			f.Block = index
			f.Offset = int64(bodyStart)
			blocks = append(blocks, report)
			findings = append(findings, f)
			return blocks, findings
		}

		report.SyncOffset = bodyEnd
		syncBytes := data[bodyEnd:syncEnd]
		report.SyncOK = bytes.Equal(syncBytes, header.Sync)
		if !report.SyncOK {
			f := newFinding(CodeSyncMismatch, SeverityBlock,
				fmt.Sprintf("block %d trailing %d-byte sync marker at offset %d does not match header sync marker",
					index, SyncSize, bodyEnd))
			f.Block = index
			f.Offset = bodyEnd
			findings = append(findings, f)
		}

		body := data[bodyStart : bodyStart+int(size)]
		if schema != nil && schema.Root != nil && count >= 0 {
			switch codec {
			case CodecNull:
				sampled, bodyFindings := inspectRecordStream(opts, schema.Root, body,
					report.BodyOffset, index, count)
				report.BodyInspected = true
				report.RecordsSampled = sampled
				findings = append(findings, bodyFindings...)
			case CodecDeflate:
				if !opts.DisableDeflateInspection {
					decompressed, derr := decompressDeflate(opts, body)
					if derr != nil {
						code := CodeCompressedInvalid
						if errors.Is(derr, ErrDecompressionLimitExceeded) {
							code = CodeDecompressionLimit
						}
						f := newFinding(code, SeverityBlock,
							fmt.Sprintf("block %d deflate body at offset %d: %v", index, report.BodyOffset, derr))
						f.Block = index
						f.Offset = report.BodyOffset
						findings = append(findings, f)
					} else {
						sampled, bodyFindings := inspectRecordStream(opts, schema.Root, decompressed,
							-1, index, count)
						report.BodyInspected = true
						report.RecordsSampled = sampled
						findings = append(findings, bodyFindings...)
					}
				}
			}
		}

		blocks = append(blocks, report)
		pos = int(syncEnd)
		index++
	}

	return blocks, findings
}

// decompressDeflate decompresses an OCF deflate codec body (zlib/RFC1950
// framed, as produced by the Avro deflate codec) with a hard expansion cap.
func decompressDeflate(opts Options, compressed []byte) ([]byte, error) {
	reader, err := zlib.NewReader(bytes.NewReader(compressed))
	if err != nil {
		return nil, err
	}
	defer reader.Close()

	limited := io.LimitReader(reader, opts.MaxDecompressedBytes+1)
	out, err := io.ReadAll(limited)
	if err != nil {
		return nil, err
	}
	if int64(len(out)) > opts.MaxDecompressedBytes {
		return nil, fmt.Errorf("%w: expanded data exceeds %d bytes",
			ErrDecompressionLimitExceeded, opts.MaxDecompressedBytes)
	}
	return out, nil
}

var ErrDecompressionLimitExceeded = fmt.Errorf("avrosec: decompression limit exceeded")
