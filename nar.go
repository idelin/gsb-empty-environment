// Package nar provides a strict static security validator for Nix NAR
// (Nix Archive) binary streams.
//
// It is intended to be imported by an artifact-repository admission service
// that receives untrusted NAR bytes before storage or extraction. The
// validator parses the wire grammar with no third-party dependencies and
// fail-closes on every framing or policy violation:
//
//   - little-endian 64-bit string lengths are bounds- and overflow-checked;
//   - every 8-byte alignment padding byte must be zero (padding cannot be
//     used to smuggle hidden bytes);
//   - the fixed marker sequence ("nix-archive-1", "(", "type",
//     "directory"/"regular"/"symlink", "entry", "name", "node",
//     "executable", "contents", "target", ")") is enforced exactly;
//   - directory entry names must be non-empty, unique and strictly
//     increasing in raw byte order, and must not contain NUL bytes, '/'
//     separators or the "." / ".." jump segments;
//   - symlink targets must lexically resolve inside the archive root and
//     must not participate in a reference cycle;
//   - file contents must be exactly framed (no truncation) and no bytes may
//     follow the single root node.
//
// Typical use:
//
//	report, err := nar.Validate(reader)
//	if err != nil {
//	    var violation *nar.Violation
//	    if errors.As(err, &violation) {
//	        // reject the intake and audit violation.Code / violation.Offset
//	    }
//	    return err
//	}
//	// report.Root describes the verified tree.
package nar

import (
	"bytes"
	"io"
	"os"
)

// Validate strictly validates a NAR stream read from r using secure default
// options. On success it returns the parsed tree report; on rejection it
// returns a *Violation (wrapping ErrInvalid). The reader is consumed exactly
// to the end of the single root node; any trailing bytes are rejected.
func Validate(r io.Reader) (*Report, error) {
	return ValidateWithOptions(r, Options{})
}

// ValidateBytes strictly validates an in-memory NAR byte slice.
func ValidateBytes(data []byte) (*Report, error) {
	return Validate(bytes.NewReader(data))
}

// ValidateFile opens path and validates the NAR file. The file is closed
// before returning.
func ValidateFile(path string) (*Report, error) {
	file, err := os.Open(path)
	if err != nil {
		return nil, newViolation(CodeIO, -1, "", "opening NAR file %q: %v", path, err)
	}
	defer file.Close()
	return Validate(file)
}

// ValidateWithOptions behaves like Validate but applies the supplied options.
// The zero Options value uses secure defaults.
func ValidateWithOptions(r io.Reader, opts Options) (*Report, error) {
	if r == nil {
		return nil, newViolation(CodeIO, -1, "", "nil reader")
	}
	return newParser(r, opts).parseArchive()
}
