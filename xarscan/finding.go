package xarscan

import "encoding/json"

// Severity classifies a finding for gateway policy decisions.
type Severity int

const (
	// SeverityInfo is informational only.
	SeverityInfo Severity = iota
	// SeverityWarning indicates a suspicious or inconsistent declaration that
	// does not by itself prove exploitation.
	SeverityWarning
	// SeverityCritical indicates a concrete rejection condition: malformed
	// container, bomb, boundary violation, escape, alias, overwrite or tamper.
	SeverityCritical
)

// String returns the stable textual severity name.
func (s Severity) String() string {
	switch s {
	case SeverityWarning:
		return "warning"
	case SeverityCritical:
		return "critical"
	default:
		return "info"
	}
}

// MarshalText implements encoding.TextMarshaler so JSON reports stay readable.
func (s Severity) MarshalText() ([]byte, error) {
	return []byte(s.String()), nil
}

// Finding codes emitted by the scanner. Stable string values are part of the
// public API and are safe to match on in gateway policy code.
const (
	CodeTruncatedHeader      = "XAR_TRUNCATED_HEADER"
	CodeBadMagic             = "XAR_BAD_MAGIC"
	CodeUnsupportedVersion   = "XAR_UNSUPPORTED_VERSION"
	CodeBadHeaderLength      = "XAR_BAD_HEADER_LENGTH"
	CodeTOCTooLarge          = "XAR_TOC_TOO_LARGE"
	CodeTOCBomb              = "XAR_TOC_BOMB"
	CodeTOCRatioExceeded     = "XAR_TOC_RATIO_EXCEEDED"
	CodeTOCDecompressFailed  = "XAR_TOC_DECOMPRESS_FAILED"
	CodeTOCSizeMismatch      = "XAR_TOC_SIZE_MISMATCH"
	CodeTOCParseFailed       = "XAR_TOC_PARSE_FAILED"
	CodeTOCChecksumMissing   = "XAR_TOC_CHECKSUM_MISSING"
	CodeTOCChecksumMalformed = "XAR_TOC_CHECKSUM_MALFORMED"
	CodeTOCChecksumMismatch  = "XAR_TOC_CHECKSUM_MISMATCH"
	CodeUnknownChecksumAlg   = "XAR_CHECKSUM_ALG_UNKNOWN"
	CodeNumericInvalid       = "XAR_NUMERIC_INVALID"
	CodeRangeOverflow        = "XAR_RANGE_OVERFLOW"
	CodeRangeOutOfBounds     = "XAR_RANGE_OUT_OF_BOUNDS"
	CodeHeapAlias            = "XAR_HEAP_ALIAS"
	CodeHeapOverlap          = "XAR_HEAP_OVERLAP"
	CodePathAbsolute         = "XAR_PATH_ABSOLUTE"
	CodePathTraversal        = "XAR_PATH_TRAVERSAL"
	CodePathNUL              = "XAR_PATH_NUL"
	CodeDuplicatePath        = "XAR_DUPLICATE_PATH"
	CodeSymlinkEscape        = "XAR_SYMLINK_ESCAPE"
	CodeChecksumMalformed    = "XAR_CHECKSUM_MALFORMED"
	CodeChecksumMismatch     = "XAR_CHECKSUM_MISMATCH"
	CodeTooManyEntries       = "XAR_TOO_MANY_ENTRIES"
)

// Finding is a single detected condition.
type Finding struct {
	// Code is one of the Code* constants.
	Code string `json:"code"`
	// Severity is the policy severity.
	Severity Severity `json:"severity"`
	// Path is the logical TOC path of the responsible entry, or "<toc>" /
	// "<toc-checksum>" for container-level problems.
	Path string `json:"path,omitempty"`
	// NodeID is the XML id attribute of the responsible <file> node when known.
	NodeID string `json:"node_id,omitempty"`
	// Message is a human-readable, self-contained description.
	Message string `json:"message"`
}

// Segment is the validated heap placement of one <data> or <ea> declaration.
type Segment struct {
	Offset      uint64 `json:"offset"`
	Length      uint64 `json:"length"`
	Size        uint64 `json:"size"`
	ChecksumAlg string `json:"checksum_alg,omitempty"`
	Checksum    string `json:"checksum,omitempty"`
	InBounds    bool   `json:"in_bounds"`
}

// Entry is one flattened node of the XML file tree.
type Entry struct {
	// Path is the "/" joined logical path from the archive root.
	Path string `json:"path"`
	// Name is the node's own <name> component.
	Name string `json:"name"`
	// Type is the declared <type> (file, directory, symlink, ...).
	Type string `json:"type,omitempty"`
	// NodeID is the XML id attribute.
	NodeID string `json:"node_id,omitempty"`
	// LinkTarget is the <link> text for link-like nodes.
	LinkTarget string `json:"link_target,omitempty"`
	// Data is the validated <data> segment, when the node declares one.
	Data *Segment `json:"data,omitempty"`
	// EACount is the number of <ea> extended-attribute segments.
	EACount int `json:"ea_count,omitempty"`
}

// Report is the complete scan verdict.
type Report struct {
	// Header is the decoded binary header.
	Header Header `json:"header"`
	// HeapStart is the absolute archive offset where the heap begins
	// (header length + compressed TOC length).
	HeapStart int64 `json:"heap_start"`
	// HeapSize is the number of bytes from HeapStart to end of archive.
	HeapSize int64 `json:"heap_size"`
	// EntryCount is the number of XML <file> nodes visited.
	EntryCount int `json:"entry_count"`
	// Entries is the flattened tree, in document order.
	Entries []Entry `json:"entries"`
	// Findings lists every detected condition, in encounter order.
	Findings []Finding `json:"findings"`
	// Safe is true exactly when no critical finding was raised.
	Safe bool `json:"safe"`
}

// HasCode reports whether the report contains a finding with the given code.
func (r *Report) HasCode(code string) bool {
	if r == nil {
		return false
	}
	for i := range r.Findings {
		if r.Findings[i].Code == code {
			return true
		}
	}
	return false
}

// FindingsByCode returns all findings with the given code.
func (r *Report) FindingsByCode(code string) []Finding {
	var out []Finding
	if r == nil {
		return out
	}
	for i := range r.Findings {
		if r.Findings[i].Code == code {
			out = append(out, r.Findings[i])
		}
	}
	return out
}

// CriticalCount returns the number of critical findings.
func (r *Report) CriticalCount() int {
	n := 0
	for i := range r.Findings {
		if r.Findings[i].Severity == SeverityCritical {
			n++
		}
	}
	return n
}

// MarshalJSON ensures a non-nil findings/entries array and stable output.
func (r *Report) MarshalJSON() ([]byte, error) {
	type alias Report
	a := alias(*r)
	if a.Findings == nil {
		a.Findings = []Finding{}
	}
	if a.Entries == nil {
		a.Entries = []Entry{}
	}
	return json.Marshal(a)
}
