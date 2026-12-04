package avrosec

import (
	"fmt"
	"strings"
)

// Code identifies a concrete security finding. Codes are stable so gateway
// integrations and tests can branch on them.
type Code string

const (
	CodeBadMagic             Code = "AVRO_BAD_MAGIC"
	CodeHeaderTruncated      Code = "AVRO_HEADER_TRUNCATED"
	CodeVarintTruncated      Code = "AVRO_VARINT_TRUNCATED"
	CodeVarintTooLong        Code = "AVRO_VARINT_TOO_LONG"
	CodeVarintOverflow       Code = "AVRO_VARINT_OVERFLOW"
	CodeMetadataMapInvalid   Code = "AVRO_METADATA_MAP_INVALID"
	CodeMetadataEntryLimit   Code = "AVRO_METADATA_ENTRY_LIMIT"
	CodeSyncMarkerTruncated  Code = "AVRO_SYNC_TRUNCATED"
	CodeSchemaMissing        Code = "AVRO_SCHEMA_MISSING"
	CodeSchemaInvalidJSON    Code = "AVRO_SCHEMA_INVALID_JSON"
	CodeSchemaJSONTooDeep    Code = "AVRO_SCHEMA_JSON_TOO_DEEP"
	CodeSchemaUnsupported    Code = "AVRO_SCHEMA_UNSUPPORTED"
	CodeSchemaDuplicateName  Code = "AVRO_SCHEMA_DUPLICATE_NAME"
	CodeSchemaCycle          Code = "AVRO_SCHEMA_CYCLE"
	CodeSchemaDepthExceeded  Code = "AVRO_SCHEMA_DEPTH_EXCEEDED"
	CodeUnionDuplicateBranch Code = "AVRO_UNION_DUPLICATE_BRANCH"
	CodeUnionNestedUnion     Code = "AVRO_UNION_NESTED_UNION"
	CodeBlockCountInvalid    Code = "AVRO_BLOCK_COUNT_INVALID"
	CodeBlockSizeInvalid     Code = "AVRO_BLOCK_SIZE_INVALID"
	CodeBlockTruncated       Code = "AVRO_BLOCK_TRUNCATED"
	CodeSyncMismatch         Code = "AVRO_SYNC_MISMATCH"
	CodeFieldBoundary        Code = "AVRO_FIELD_BOUNDARY"
	CodeUnionBranchIndex     Code = "AVRO_UNION_BRANCH_INDEX"
	CodeEnumSymbolIndex      Code = "AVRO_ENUM_SYMBOL_INDEX"
	CodeInvalidUTF8          Code = "AVRO_INVALID_UTF8"
	CodeDecodeBudget         Code = "AVRO_DECODE_BUDGET_EXCEEDED"
	CodeCompressedInvalid    Code = "AVRO_COMPRESSED_INVALID"
	CodeDecompressionLimit   Code = "AVRO_DECOMPRESSION_LIMIT"
	CodeUnknownCodec         Code = "AVRO_UNKNOWN_CODEC"
	CodeScannerError         Code = "AVRO_SCANNER_ERROR"
)

// Severity classifies a finding for gateway policy decisions.
type Severity int

const (
	// SeverityBlock means the container must be rejected/quarantined.
	SeverityBlock Severity = iota
	// SeverityWarn means structural inspection succeeded but policy notes
	// something (for example an unknown codec that cannot be deep-inspected).
	SeverityWarn
)

// Finding is one detected issue. Offset and Block are -1 when not applicable.
type Finding struct {
	Code     Code
	Severity Severity
	Message  string
	// Path is a schema JSON pointer-ish path or a header/block location.
	Path string
	// Offset is the absolute file offset associated with the finding.
	Offset int64
	// Block is the zero-based block index associated with the finding.
	Block int
}

func newFinding(code Code, severity Severity, message string) Finding {
	return Finding{Code: code, Severity: severity, Message: message, Offset: -1, Block: -1}
}

// BlockReport summarises per-block framing verification.
type BlockReport struct {
	Index          int
	Count          int64
	Size           int64
	HeaderOffset   int64
	BodyOffset     int64
	SyncOffset     int64
	SyncOK         bool
	BodyInspected  bool
	RecordsSampled int64
}

// SchemaInfo is the compiled, statically analysed avro.schema metadata.
type SchemaInfo struct {
	Raw        []byte
	Root       *Node
	MaxDepth   int
	NamedCount int
	// Cycles lists reference cycles as name chains, e.g. ["Node","Node"].
	Cycles [][]string
}

// Report is the complete scan result.
type Report struct {
	Bytes      int
	Options    Options
	MagicOK    bool
	Codec      string
	SyncMarker []byte
	Schema     *SchemaInfo
	Blocks     []BlockReport
	Findings   []Finding
}

// OK reports whether the container has no blocking findings. Warnings do not
// affect the result.
func (r *Report) OK() bool {
	for _, f := range r.Findings {
		if f.Severity == SeverityBlock {
			return false
		}
	}
	return true
}

// BlockingFindings returns all SeverityBlock findings.
func (r *Report) BlockingFindings() []Finding {
	var out []Finding
	for _, f := range r.Findings {
		if f.Severity == SeverityBlock {
			out = append(out, f)
		}
	}
	return out
}

// Warnings returns all SeverityWarn findings.
func (r *Report) Warnings() []Finding {
	var out []Finding
	for _, f := range r.Findings {
		if f.Severity == SeverityWarn {
			out = append(out, f)
		}
	}
	return out
}

// Err returns a *FindingsError when the report contains blocking findings,
// and nil otherwise.
func (r *Report) Err() error {
	blocking := r.BlockingFindings()
	if len(blocking) == 0 {
		return nil
	}
	return &FindingsError{Findings: blocking}
}

// FindingsError aggregates blocking findings for gateway logging.
type FindingsError struct {
	Findings []Finding
}

func (e *FindingsError) Error() string {
	var b strings.Builder
	fmt.Fprintf(&b, "avrosec: rejected Avro OCF payload with %d finding(s):", len(e.Findings))
	for _, f := range e.Findings {
		fmt.Fprintf(&b, "\n  - [%s] %s", f.Code, f.Message)
		if f.Path != "" {
			fmt.Fprintf(&b, " path=%s", f.Path)
		}
		if f.Block >= 0 {
			fmt.Fprintf(&b, " block=%d", f.Block)
		}
		if f.Offset >= 0 {
			fmt.Fprintf(&b, " offset=%d", f.Offset)
		}
	}
	return b.String()
}

// Options tunes the security limits. The zero value is already a strict,
// safe configuration; use DefaultOptions for an explicit baseline.
type Options struct {
	// MaxSchemaDepth is the maximum allowed schema type nesting depth.
	// Zero defaults to 64.
	MaxSchemaDepth int
	// MaxJSONNesting bounds raw JSON brace/bracket nesting before parse.
	// Zero defaults to 1024.
	MaxJSONNesting int
	// MaxMetadataEntries bounds metadata map entries and map blocks.
	// Zero defaults to 64.
	MaxMetadataEntries int
	// MaxSampleRecords is the number of records boundary-checked per
	// uncompressed block. Zero defaults to 32. Blocks with fewer records
	// are checked in full and must consume the body exactly.
	MaxSampleRecords int
	// MaxDecodeSteps bounds walker operations to stop amplification via
	// zero-byte-heavy constructs. Zero defaults to 2,000,000.
	MaxDecodeSteps int
	// MaxDecompressedBytes caps zlib expansion for deflate blocks.
	// Zero defaults to 64 MiB.
	MaxDecompressedBytes int64
	// AllowRecursiveSchema permits cyclic named references. Cyclic schemas
	// are blocked by default because naive recursive decoders can exhaust
	// the stack.
	AllowRecursiveSchema bool
	// DisableDeflateInspection skips decompression and boundary walking of
	// deflate blocks (framing/sync checks still run).
	DisableDeflateInspection bool
	// RejectUnknownCodec turns unknown avro.codec values into blocking
	// findings instead of warnings.
	RejectUnknownCodec bool
}

// DefaultOptions returns the strict built-in policy.
func DefaultOptions() Options {
	return Options{
		MaxSchemaDepth:           64,
		MaxJSONNesting:           1024,
		MaxMetadataEntries:       64,
		MaxSampleRecords:         32,
		MaxDecodeSteps:           2_000_000,
		MaxDecompressedBytes:     64 << 20,
		AllowRecursiveSchema:     false,
		DisableDeflateInspection: false,
		RejectUnknownCodec:       false,
	}
}

func (o Options) normalize() Options {
	d := DefaultOptions()
	if o.MaxSchemaDepth <= 0 {
		o.MaxSchemaDepth = d.MaxSchemaDepth
	}
	if o.MaxJSONNesting <= 0 {
		o.MaxJSONNesting = d.MaxJSONNesting
	}
	if o.MaxMetadataEntries <= 0 {
		o.MaxMetadataEntries = d.MaxMetadataEntries
	}
	if o.MaxSampleRecords <= 0 {
		o.MaxSampleRecords = d.MaxSampleRecords
	}
	if o.MaxDecodeSteps <= 0 {
		o.MaxDecodeSteps = d.MaxDecodeSteps
	}
	if o.MaxDecompressedBytes <= 0 {
		o.MaxDecompressedBytes = d.MaxDecompressedBytes
	}
	return o
}

// Codec names defined by the Avro OCF specification.
const (
	CodecNull    = "null"
	CodecDeflate = "deflate"
)

// Scan validates an OCF payload with the default strict policy. It never
// panics on malformed input: every attack class is reported as a Finding.
func Scan(data []byte) *Report {
	return ScanOptions(data, Options{})
}

// ScanOptions validates an OCF payload with custom limits.
func ScanOptions(data []byte, opts Options) (report *Report) {
	opts = opts.normalize()
	report = &Report{Bytes: len(data), Options: opts}

	// Last-resort fail-closed guard: any unexpected scanner bug on hostile
	// input becomes a blocking finding instead of crashing the gateway.
	defer func() {
		if recovered := recover(); recovered != nil {
			report = &Report{
				Bytes:   len(data),
				Options: opts,
				Findings: []Finding{newFinding(CodeScannerError, SeverityBlock,
					fmt.Sprintf("scanner panic recovered: %v", recovered))},
			}
		}
	}()

	header, headerFindings := parseHeader(data, opts)
	report.Findings = append(report.Findings, headerFindings...)
	if header == nil || len(headerFindings) > 0 {
		return report
	}

	report.MagicOK = true
	report.SyncMarker = append([]byte(nil), header.Sync...)

	codec := CodecNull
	if rawCodec, ok := header.Metadata["avro.codec"]; ok && len(rawCodec) > 0 {
		codec = string(rawCodec)
	}
	report.Codec = codec
	if codec != CodecNull && codec != CodecDeflate {
		severity := SeverityWarn
		if opts.RejectUnknownCodec {
			severity = SeverityBlock
		}
		f := newFinding(CodeUnknownCodec, severity,
			fmt.Sprintf("unsupported avro.codec %q: block bodies are not deep-inspected", codec))
		f.Path = "metadata.avro.codec"
		report.Findings = append(report.Findings, f)
	}

	var schemaInfo *SchemaInfo
	schemaClean := false
	schemaRaw, hasSchema := header.Metadata["avro.schema"]
	if !hasSchema {
		f := newFinding(CodeSchemaMissing, SeverityBlock,
			"metadata map lacks required avro.schema entry")
		f.Path = "metadata.avro.schema"
		report.Findings = append(report.Findings, f)
	} else {
		var schemaFindings []Finding
		schemaInfo, schemaFindings = AnalyzeSchema(schemaRaw, opts)
		report.Schema = schemaInfo
		report.Findings = append(report.Findings, schemaFindings...)
		schemaClean = schemaInfo != nil && schemaInfo.Root != nil && len(schemaFindings) == 0
	}

	var walkSchema *SchemaInfo
	if schemaClean {
		walkSchema = schemaInfo
	}
	blocks, blockFindings := scanBlocks(data, header, opts, walkSchema, codec)
	report.Blocks = blocks
	report.Findings = append(report.Findings, blockFindings...)

	return report
}

// Validate is the gateway-facing convenience entry point: it returns nil when
// the payload passes the strict default policy, or a *FindingsError.
func Validate(data []byte) error {
	return Scan(data).Err()
}
