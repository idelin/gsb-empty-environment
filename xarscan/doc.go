// Package xarscan is a standard-library-only static admission scanner for
// XAR archives, the container format used by macOS .pkg installers and by
// standalone .xar files.
//
// The scanner parses the fixed 28-byte big-endian XAR header, expands the
// zlib-compressed XML table of contents (TOC) behind configurable
// compression-ratio and byte budgets to reject decompression bombs, and
// verifies the TOC self-checksum together with the data-heap start boundary.
// It then walks the XML file tree and validates every data/extended-attribute
// segment declared through offset/length/size/checksum:
//
//   - heap ranges that escape the archive or overflow uint64 arithmetic;
//   - distinct entries aliasing the same heap offset (smuggled aliases);
//   - absolute paths and "../" / backslash path traversal;
//   - symbolic links whose target resolves outside the archive;
//   - duplicate logical paths that would overwrite earlier entries;
//   - heap bytes whose actual digest differs from the declared checksum.
//
// All content problems are reported as Findings on the returned Report with
// Safe set to false when any critical finding exists. Scan only reads bytes
// and never extracts or executes archive contents.
//
// Basic usage:
//
//	report, err := xarscan.ScanBytes(archiveBytes, xarscan.DefaultOptions())
//	if err != nil {
//	    // infrastructure / I/O failure
//	}
//	if !report.Safe {
//	    for _, f := range report.Findings {
//	        log.Printf("[%s] %s: %s", f.Code, f.Path, f.Message)
//	    }
//	    // quarantine the archive
//	}
//
// For large files use ScanFile or Scan with an io.ReaderAt and its size so
// that only the TOC and the referenced heap ranges are read and hashed.
package xarscan
