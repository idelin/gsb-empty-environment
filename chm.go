// Package chm implements a zero-external-dependency static structural and
// adversarial anomaly detector for Microsoft Info-Tech Storage Format v3
// (ITSF), the binary container used by Windows compiled HTML help files
// (.chm).
//
// InspectChm parses the ITSF main header, the Header Section Table, the
// ITSP directory header, ENCINT variable-length integers, PMGL leaf and
// PMGI index B-tree chunks, Content Section 0/1 byte mappings, the LZXC
// control data and the ResetTable, and enforces the security invariants
// needed by an email-attachment sandbox / terminal admission gateway:
// region bounds and non-overlap, chain cycle detection, double-view interval
// overlaps, reset-table monotonicity, path normalization and case-fold
// conflicts, and hidden/orphan directory blocks.
//
// The package never decompresses LZX and never executes CHM content; it is
// a pure static analyzer.
package chm

import (
	"sort"
	"strings"
)

// Severity classifies a finding for gateway policy decisions.
type Severity int

const (
	SeverityInfo     Severity = 1
	SeverityLow      Severity = 2
	SeverityMedium   Severity = 3
	SeverityHigh     Severity = 4
	SeverityCritical Severity = 5
)

// String returns the stable textual severity name used in JSON output.
func (s Severity) String() string {
	switch s {
	case SeverityInfo:
		return "info"
	case SeverityLow:
		return "low"
	case SeverityMedium:
		return "medium"
	case SeverityHigh:
		return "high"
	case SeverityCritical:
		return "critical"
	default:
		return "unknown"
	}
}

// FindingCode is the stable machine-readable identifier of an anomaly class.
type FindingCode string

const (
	CodeInputTooLarge              FindingCode = "INPUT_SIZE_LIMIT"
	CodeItsfHeaderTruncated        FindingCode = "ITSF_HEADER_TRUNCATED"
	CodeItsfMagicMismatch          FindingCode = "ITSF_MAGIC_MISMATCH"
	CodeItsfVersionUnsupported     FindingCode = "ITSF_VERSION_UNSUPPORTED"
	CodeItsfHeaderLengthInvalid    FindingCode = "ITSF_HEADER_LENGTH_INVALID"
	CodeHeaderRegionOutOfBounds    FindingCode = "HEADER_REGION_OUT_OF_BOUNDS"
	CodeHeaderRegionOverlap        FindingCode = "HEADER_REGION_OVERLAP"
	CodeHS0LengthInvalid           FindingCode = "HS0_LENGTH_INVALID"
	CodeHS0FileSizeMismatch        FindingCode = "HS0_FILE_SIZE_MISMATCH"
	CodeItspMagicMismatch          FindingCode = "ITSP_MAGIC_MISMATCH"
	CodeItspVersionUnsupported     FindingCode = "ITSP_VERSION_UNSUPPORTED"
	CodeItspHeaderLengthInvalid    FindingCode = "ITSP_HEADER_LENGTH_INVALID"
	CodeItspChunkSizeInvalid       FindingCode = "ITSP_CHUNK_SIZE_INVALID"
	CodeItspDensityInvalid         FindingCode = "ITSP_DENSITY_INVALID"
	CodeItspDepthInvalid           FindingCode = "ITSP_DEPTH_INVALID"
	CodeItspChunkRangeInvalid      FindingCode = "ITSP_CHUNK_RANGE_INVALID"
	CodeItspDirectoryAreaOverflow  FindingCode = "ITSP_DIRECTORY_AREA_OVERFLOW"
	CodeEncintNonCanonical         FindingCode = "ENCINT_NON_CANONICAL"
	CodeEncintOverflow             FindingCode = "ENCINT_OVERFLOW"
	CodeEncintTruncated            FindingCode = "ENCINT_TRUNCATED"
	CodeChunkMagicMismatch         FindingCode = "DIR_CHUNK_MAGIC_MISMATCH"
	CodeChunkTailInvalid           FindingCode = "DIR_CHUNK_TAIL_LENGTH_INVALID"
	CodeChunkReservedNonZero       FindingCode = "DIR_CHUNK_RESERVED_NONZERO"
	CodeQuickRefOutOfBounds        FindingCode = "QUICKREF_OFFSET_OUT_OF_BOUNDS"
	CodeQuickRefMismatch           FindingCode = "QUICKREF_TABLE_MISMATCH"
	CodePmglChainCycle             FindingCode = "PMGL_CHAIN_CYCLE"
	CodePmglPrevLinkMismatch       FindingCode = "PMGL_PREV_LINK_MISMATCH"
	CodePmglNextOutOfRange         FindingCode = "PMGL_NEXT_CHUNK_OUT_OF_RANGE"
	CodePmglBrokenChain            FindingCode = "PMGL_CHAIN_BROKEN"
	CodePmglOrphanHiddenBlock      FindingCode = "PMGL_ORPHAN_HIDDEN_BLOCK"
	CodePmgiRootMissing            FindingCode = "PMGI_ROOT_MISSING"
	CodePmgiKeyOrderViolation      FindingCode = "PMGI_KEY_ORDER_VIOLATION"
	CodePmgiGraphCycle             FindingCode = "PMGI_GRAPH_CYCLE"
	CodePmgiTargetInvalid          FindingCode = "PMGI_TARGET_INVALID"
	CodePmgiLeafUnreachable        FindingCode = "PMGI_LEAF_NOT_INDEXED"
	CodePmgiOrphanBlock            FindingCode = "PMGI_ORPHAN_BLOCK"
	CodeDirEntryTruncated          FindingCode = "DIR_ENTRY_TRUNCATED"
	CodeDirNameInvalidUTF8         FindingCode = "DIR_NAME_INVALID_UTF8"
	CodeContentSectionInvalid      FindingCode = "CONTENT_SECTION_INVALID"
	CodeFileRangeOutOfBounds       FindingCode = "FILE_RANGE_OUT_OF_BOUNDS"
	CodeContentRangeOverlap        FindingCode = "CONTENT_RANGE_OVERLAP"
	CodeSection1LogicalBounds      FindingCode = "SECTION1_LOGICAL_RANGE_INVALID"
	CodeInflationRatioExceeded     FindingCode = "SECTION1_INFLATION_RATIO_EXCEEDED"
	CodeHiddenIsolatedRegion       FindingCode = "HIDDEN_ISOLATED_BYTE_REGION"
	CodeLzxcTruncated              FindingCode = "LZXC_TRUNCATED"
	CodeLzxcMagicMismatch          FindingCode = "LZXC_MAGIC_MISMATCH"
	CodeLzxcParamsInvalid          FindingCode = "LZXC_PARAMS_INVALID"
	CodeLzxcVersionUnexpected      FindingCode = "LZXC_VERSION_UNEXPECTED"
	CodeResetVersionInvalid        FindingCode = "RESETTABLE_VERSION_INVALID"
	CodeResetEntrySizeInvalid      FindingCode = "RESETTABLE_ENTRY_SIZE_INVALID"
	CodeResetTableBoundsInvalid    FindingCode = "RESETTABLE_BOUNDS_INVALID"
	CodeResetOffsetNotMonotonic    FindingCode = "RESET_OFFSET_NOT_MONOTONIC"
	CodeResetOffsetOutOfContent    FindingCode = "RESET_OFFSET_OUT_OF_CONTENT"
	CodeResetContentLengthMismatch FindingCode = "RESET_CONTENT_LENGTH_MISMATCH"
	CodePathNotAbsolute            FindingCode = "PATH_NOT_ABSOLUTE"
	CodePathInvalidUTF8            FindingCode = "PATH_INVALID_UTF8"
	CodePathNulByte                FindingCode = "PATH_NUL_BYTE"
	CodePathBackslash              FindingCode = "PATH_BACKSLASH"
	CodePathDotSegment             FindingCode = "PATH_DOT_SEGMENT"
	CodePathTraversalSegment       FindingCode = "PATH_TRAVERSAL_SEGMENT"
	CodePathTooLong                FindingCode = "PATH_TOO_LONG"
	CodePathCaseFoldConflict       FindingCode = "PATH_CASE_FOLD_CONFLICT"
	CodeDataSpaceMetadataTamper    FindingCode = "DATASPACE_METADATA_TAMPER"
	CodePayloadRiskMark            FindingCode = "PAYLOAD_RISK_MARK"
)

// ChmFinding is a single structured anomaly emitted by the inspector.
type ChmFinding struct {
	// Code is the stable machine-readable anomaly identifier.
	Code FindingCode `json:"code"`
	// Severity is the policy-relevant severity.
	Severity Severity `json:"severity"`
	// Message is a human-readable description (English, stable wording).
	Message string `json:"message"`
	// Offset is the absolute byte offset in the input image when applicable.
	Offset int64 `json:"offset,omitempty"`
	// Chunk is the directory chunk number when the anomaly is chunk-scoped.
	Chunk int `json:"chunk,omitempty"`
	// Path is the directory entry path involved when applicable.
	Path string `json:"path,omitempty"`
	// Value carries the offending numeric value when applicable.
	Value uint64 `json:"value,omitempty"`
	// Details carries structured, code-specific context.
	Details map[string]any `json:"details,omitempty"`
}

// ChmPolicy tunes the static inspection. Zero value is usable and resolves to
// DefaultPolicy via withDefaults.
type ChmPolicy struct {
	// MaxInputBytes caps the accepted image size; 0 means no cap.
	MaxInputBytes int64 `json:"max_input_bytes,omitempty"`
	// MaxInflationRatio is the maximum allowed uncompressed/compressed ratio
	// inferred from ResetTable metadata; 0 defaults to 256.
	MaxInflationRatio float64 `json:"max_inflation_ratio,omitempty"`
	// MinHiddenGapBytes is the minimum unreferenced Section 0 gap size that
	// triggers HIDDEN_ISOLATED_BYTE_REGION; 0 defaults to 16.
	MinHiddenGapBytes int `json:"min_hidden_gap_bytes,omitempty"`
	// MaxPathBytes rejects directory names longer than this; 0 defaults to
	// 4096.
	MaxPathBytes int `json:"max_path_bytes,omitempty"`
	// ScanHiddenSlack enables signature scanning of the slack gap between
	// the declared directory area end and Content Section 0 start.
	ScanHiddenSlack *bool `json:"scan_hidden_slack,omitempty"`
	// StrictPaths enables the full path normalization invariant set.
	StrictPaths *bool `json:"strict_paths,omitempty"`
}

// DefaultPolicy returns the recommended gateway policy.
func DefaultPolicy() ChmPolicy {
	scanSlack := true
	strictPaths := true
	return ChmPolicy{
		MaxInputBytes:     0,
		MaxInflationRatio: 256,
		MinHiddenGapBytes: 16,
		MaxPathBytes:      4096,
		ScanHiddenSlack:   &scanSlack,
		StrictPaths:       &strictPaths,
	}
}

func (p ChmPolicy) withDefaults() ChmPolicy {
	if p.MaxInflationRatio <= 0 {
		p.MaxInflationRatio = 256
	}
	if p.MinHiddenGapBytes <= 0 {
		p.MinHiddenGapBytes = 16
	}
	if p.MaxPathBytes <= 0 {
		p.MaxPathBytes = 4096
	}
	if p.ScanHiddenSlack == nil {
		v := true
		p.ScanHiddenSlack = &v
	}
	if p.StrictPaths == nil {
		v := true
		p.StrictPaths = &v
	}
	return p
}

func (p ChmPolicy) scanSlackEnabled() bool   { return p.ScanHiddenSlack == nil || *p.ScanHiddenSlack }
func (p ChmPolicy) strictPathsEnabled() bool { return p.StrictPaths == nil || *p.StrictPaths }

// ChmFile is one parsed directory entry.
type ChmFile struct {
	Name     string   `json:"name"`
	Section  uint32   `json:"section"`
	Offset   uint64   `json:"offset"`
	Length   uint64   `json:"length"`
	Chunk    int      `json:"chunk"`
	EntryIdx int      `json:"entry_index"`
	Flags    []string `json:"flags,omitempty"`
}

// ChmItspInfo is the parsed ITSP directory header.
type ChmItspInfo struct {
	Version        uint32 `json:"version"`
	HeaderLength   uint32 `json:"header_length"`
	ChunkSize      uint32 `json:"chunk_size"`
	Density        uint32 `json:"density"`
	Depth          uint32 `json:"depth"`
	RootIndexChunk int64  `json:"root_index_chunk"`
	FirstPmglChunk int64  `json:"first_pmgl_chunk"`
	LastPmglChunk  int64  `json:"last_pmgl_chunk"`
	NumChunks      uint32 `json:"num_chunks"`
	LanguageID     uint32 `json:"language_id"`
	GUID           string `json:"guid,omitempty"`
	DirAreaStart   int64  `json:"dir_area_start"`
	DirAreaEnd     int64  `json:"dir_area_end"`
}

// ChmHeaderInfo is the parsed ITSF main header and Header Section 0.
type ChmHeaderInfo struct {
	Magic         string       `json:"magic"`
	Version       uint32       `json:"version"`
	HeaderLength  uint32       `json:"header_length"`
	HS0Offset     int64        `json:"header_section_0_offset"`
	HS0Length     int64        `json:"header_section_0_length"`
	HS1Offset     int64        `json:"header_section_1_offset"`
	HS1Length     int64        `json:"header_section_1_length"`
	ContentOffset int64        `json:"content_offset"`
	HS0FileSize   int64        `json:"header0_file_size"`
	InputSize     int64        `json:"input_size"`
	ITSP          *ChmItspInfo `json:"itsp,omitempty"`
}

// ChmChunkInfo describes one directory chunk slot or a hidden slack block.
type ChmChunkInfo struct {
	Index             int    `json:"index"`
	Kind              string `json:"kind"`
	FileOffset        int64  `json:"file_offset"`
	TailLength        uint32 `json:"tail_length"`
	PrevChunk         int64  `json:"prev_chunk"`
	NextChunk         int64  `json:"next_chunk"`
	EntryCount        int    `json:"entry_count"`
	InPmglChain       bool   `json:"in_pmgl_chain"`
	ReachableFromPMGI bool   `json:"reachable_from_pmgi"`
	HiddenInSlack     bool   `json:"hidden_in_slack"`
}

// ChmDirectoryInfo summarizes the B-tree / chunk graph.
type ChmDirectoryInfo struct {
	Chunks     []ChmChunkInfo `json:"chunks"`
	PmglChain  []int          `json:"pmgl_chain"`
	PmgiReach  []int          `json:"pmgi_reachable"`
	Orphans    []int          `json:"orphan_chunks"`
	EntryCount int            `json:"entry_count"`
}

// ChmSectionInfo summarizes one content section mapping.
type ChmSectionInfo struct {
	Number       int    `json:"number"`
	BaseOffset   int64  `json:"base_offset"`
	Entries      int    `json:"entries"`
	OverlapPairs int    `json:"overlap_pairs"`
	LogicalEnd   uint64 `json:"logical_end,omitempty"`
}

// ChmLzxcInfo is the parsed LZXC ControlData stream.
type ChmLzxcInfo struct {
	Path          string `json:"path"`
	Count         uint32 `json:"dword_count"`
	Version       uint32 `json:"version"`
	ResetInterval uint32 `json:"reset_interval"`
	WindowSize    uint32 `json:"window_size"`
	CacheSize     uint32 `json:"cache_size"`
	StreamOffset  int64  `json:"stream_file_offset"`
	StreamLength  uint64 `json:"stream_length"`
}

// ChmResetTableInfo is the parsed ResetTable metadata and reset offsets.
type ChmResetTableInfo struct {
	Path            string   `json:"path"`
	Version         uint32   `json:"version"`
	BlockCount      uint32   `json:"block_count"`
	EntrySize       uint32   `json:"entry_size"`
	TableOffset     uint32   `json:"table_offset"`
	UncompressedLen uint64   `json:"uncompressed_len"`
	CompressedLen   uint64   `json:"compressed_len"`
	BlockLen        uint64   `json:"block_len"`
	Offsets         []uint64 `json:"reset_offsets"`
	StreamOffset    int64    `json:"stream_file_offset"`
}

// ChmSummary contains aggregate counters.
type ChmSummary struct {
	FindingsTotal int            `json:"findings_total"`
	BySeverity    map[string]int `json:"by_severity"`
	ByCode        map[string]int `json:"by_code"`
	Files         int            `json:"files"`
	Chunks        int            `json:"chunks"`
	MaxSeverity   string         `json:"max_severity"`
}

// ChmReport is the structured result of InspectChm.
type ChmReport struct {
	// InputSize is the number of bytes inspected.
	InputSize int64 `json:"input_size"`
	// Clean is true when no findings were emitted.
	Clean bool `json:"clean"`
	// Risk is the highest severity among findings (0 when clean).
	Risk Severity `json:"risk_severity"`
	// Blocked is true when at least one High/Critical finding exists.
	Blocked bool `json:"blocked"`
	// Findings is the sorted list of structured anomalies.
	Findings []ChmFinding `json:"findings"`
	// Summary holds aggregate counters.
	Summary ChmSummary `json:"summary"`
	// Header is the parsed ITSF/ITSP header view (nil when the main header
	// could not be read).
	Header *ChmHeaderInfo `json:"header,omitempty"`
	// Directory is the chunk graph view.
	Directory *ChmDirectoryInfo `json:"directory,omitempty"`
	// Files are all directory entries recovered from reachable and orphan
	// chunks.
	Files []ChmFile `json:"files,omitempty"`
	// Sections summarizes the content section mappings.
	Sections []ChmSectionInfo `json:"sections,omitempty"`
	// Lzxc is the parsed ControlData when present and recognizable.
	Lzxc *ChmLzxcInfo `json:"lzxc,omitempty"`
	// ResetTable is the parsed ResetTable when present and recognizable.
	ResetTable *ChmResetTableInfo `json:"reset_table,omitempty"`
}

// HasCode reports whether the report contains a finding with the given code.
func (r *ChmReport) HasCode(code FindingCode) bool {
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

// FindingsWithCode returns all findings with the given code.
func (r *ChmReport) FindingsWithCode(code FindingCode) []ChmFinding {
	if r == nil {
		return nil
	}
	var out []ChmFinding
	for i := range r.Findings {
		if r.Findings[i].Code == code {
			out = append(out, r.Findings[i])
		}
	}
	return out
}

// MaxSeverity returns the highest severity present in the report.
func (r *ChmReport) MaxSeverity() Severity {
	if r == nil {
		return SeverityInfo
	}
	var max Severity
	for i := range r.Findings {
		if r.Findings[i].Severity > max {
			max = r.Findings[i].Severity
		}
	}
	return max
}

// scanner carries the mutable inspection state.
type scanner struct {
	data       []byte
	pol        ChmPolicy
	rep        *ChmReport
	hdr        *ChmHeaderInfo
	itsp       *ChmItspInfo
	itspUsable bool
	files      []ChmFile
	// parsed chunks keyed by physical slot index; hidden slack chunks use
	// negative synthetic indices.
	chunks map[int]*parsedChunk
	order  []int

	// section1LogicalEnd is the maximum (offset+length) of Section 1 entries.
	section1LogicalEnd uint64
}

type parsedChunk struct {
	info         ChmChunkInfo
	raw          []byte
	entries      []parsedEntry
	indexKeys    []parsedIndexKey
	recordStarts []int // chunk-relative start offset of each record
	parseError   error
}

type parsedEntry struct {
	name      string
	nameRaw   []byte
	nameStart int // chunk-relative offset of the name length ENCINT
	nameEnd   int // chunk-relative offset after the name bytes
	section   uint64
	offset    uint64
	length    uint64
}

type parsedIndexKey struct {
	key      string
	keyRaw   []byte
	target   int64
	keyStart int
}

// InspectChm performs end-to-end static structural and adversarial detection
// on a raw CHM/ITSF image. A nil/empty or fully malformed input is returned
// as a report carrying Critical findings rather than a Go error; the error
// return is reserved for programmer-level policy problems.
func InspectChm(data []byte, policy ChmPolicy) (*ChmReport, error) {
	pol := policy.withDefaults()
	rep := &ChmReport{
		InputSize: int64(len(data)),
		Findings:  []ChmFinding{},
		Files:     []ChmFile{},
		Sections:  []ChmSectionInfo{},
		Summary: ChmSummary{
			BySeverity: map[string]int{},
			ByCode:     map[string]int{},
		},
	}
	sc := &scanner{
		data:   data,
		pol:    pol,
		rep:    rep,
		chunks: map[int]*parsedChunk{},
	}

	if pol.MaxInputBytes > 0 && int64(len(data)) > pol.MaxInputBytes {
		sc.add(CodeInputTooLarge, SeverityLow, 0, "", 0,
			map[string]any{"input_size": len(data), "max_input_bytes": pol.MaxInputBytes},
			"input exceeds policy MaxInputBytes (%d > %d); inspection continues",
			len(data), pol.MaxInputBytes)
	}

	sc.parseHeader()
	if sc.itsp != nil && sc.itspUsable {
		sc.parseDirectory()
	}
	sc.auditPaths()
	sc.auditSections()
	sc.auditDataSpaceMetadata()
	sc.finalize()
	return rep, nil
}

func (s *scanner) add(code FindingCode, sev Severity, offset int64, path string, chunk int, details map[string]any, format string, args ...any) {
	f := ChmFinding{
		Code:     code,
		Severity: sev,
		Message:  sprintf(format, args...),
		Offset:   offset,
		Chunk:    chunk,
		Path:     path,
		Details:  details,
	}
	s.rep.Findings = append(s.rep.Findings, f)
}

func (s *scanner) addf(code FindingCode, sev Severity, format string, args ...any) {
	s.add(code, sev, 0, "", 0, nil, format, args...)
}

func (s *scanner) finalize() {
	findings := s.rep.Findings
	sort.SliceStable(findings, func(i, j int) bool {
		if findings[i].Severity != findings[j].Severity {
			return findings[i].Severity > findings[j].Severity
		}
		if findings[i].Code != findings[j].Code {
			return findings[i].Code < findings[j].Code
		}
		return findings[i].Offset < findings[j].Offset
	})

	summary := ChmSummary{
		FindingsTotal: len(findings),
		BySeverity:    map[string]int{},
		ByCode:        map[string]int{},
		Files:         len(s.files),
		Chunks:        len(s.order),
	}
	maxSev := Severity(0)
	for i := range findings {
		f := findings[i]
		summary.BySeverity[f.Severity.String()]++
		summary.ByCode[string(f.Code)]++
		if f.Severity > maxSev {
			maxSev = f.Severity
		}
	}
	if maxSev > 0 {
		summary.MaxSeverity = maxSev.String()
	}
	s.rep.Summary = summary
	s.rep.Findings = findings
	s.rep.Files = s.files
	s.rep.Risk = maxSev
	s.rep.Clean = len(findings) == 0
	s.rep.Blocked = maxSev >= SeverityHigh
}

// foldLower performs case-insensitive dictionary folding for CHM name keys.
// CHM paths are case-insensitive on Windows; strings.ToLower is sufficient
// for the ASCII/GUID names used by ITSF while remaining UTF-8 safe.
func foldLower(name string) string {
	return strings.ToLower(name)
}
