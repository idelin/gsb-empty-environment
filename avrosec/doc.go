// Package avrosec is a static, fail-closed security scanner for Apache Avro
// Object Container Files (OCF, magic "Obj\x01").
//
// It is intended to be imported by a streaming data ingestion gateway and
// invoked before any general-purpose Avro decoder processes an externally
// delivered container. The scanner uses only the Go standard library and
// never performs unbounded slicing or unbounded recursion on attacker input.
//
// Detection coverage:
//
//   - OCF magic and the binary metadata map, including bounded Varint/ZigZag
//     decoding with explicit 64-bit shift-overflow protection;
//   - static analysis of the avro.schema JSON: cyclic named references
//     (records and unions), nesting depth limits and illegal duplicate or
//     nested union branches;
//   - per-block record count and compressed-body length validation
//     (non-negative and within the file), plus strict comparison of each
//     block's trailing 16-byte sync marker against the header marker;
//   - bounded boundary spot-checks of variable-length fields in uncompressed
//     (null codec) blocks, and optional bounded zlib inspection of deflate
//     blocks.
//
// Typical gateway usage:
//
//	if err := avrosec.Validate(payload); err != nil {
//	    // reject / quarantine the delivery
//	}
//
// For structured handling use Scan or ScanOptions and inspect Report.Findings.
package avrosec
