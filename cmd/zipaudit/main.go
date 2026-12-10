// Command zipaudit streams a sequential ZIP local-entry archive through the
// zipstream parser and emits one JSON audit record per verified entry.
//
// It is the reference gateway integration: bytes are read in configurable
// chunks (use -chunk=1 for byte-at-a-time feeding), path traversal is
// rejected by default, and any format/checksum/truncation failure is
// reported on stderr with the precise absolute byte offset and exit code 1.
//
// Usage:
//
//	zipaudit [flags] [archive.zip]
//	cat archive.zip | zipaudit
package main

import (
	"encoding/json"
	"errors"
	"flag"
	"fmt"
	"io"
	"os"

	"formal.local/w11-3a34e05762/zipstream"
)

type auditHandler struct {
	out io.Writer
}

func (h *auditHandler) OnEntryStart(*zipstream.Entry) error { return nil }
func (h *auditHandler) OnPayload([]byte) error              { return nil }

func (h *auditHandler) OnEntryEnd(e *zipstream.Entry) error {
	record := map[string]any{
		"index":             e.Index,
		"name":              e.Name,
		"method":            e.Method,
		"flags":             e.Flags,
		"crc32":             fmt.Sprintf("%08x", e.CRC32),
		"compressed_size":   e.CompressedSize,
		"uncompressed_size": e.UncompressedSize,
		"header_offset":     e.HeaderOffset,
		"name_offset":       e.NameOffset,
		"extra_offset":      e.ExtraOffset,
		"data_descriptor":   e.DataDescriptor,
		"descriptor_signed": e.DescriptorSigned,
		"zip64":             e.Zip64,
		"modified_time":     e.ModTime,
		"modified_date":     e.ModDate,
	}
	enc := json.NewEncoder(h.out)
	enc.SetEscapeHTML(false)
	return enc.Encode(record)
}

func reportFailure(err error) {
	var pe *zipstream.Error
	if errors.As(err, &pe) {
		fmt.Fprintf(os.Stderr,
			"zipaudit: AUDIT FAILURE kind=%v offset=%d: %s\n",
			pe.Kind, pe.Offset, pe.Message)
		return
	}
	fmt.Fprintf(os.Stderr, "zipaudit: AUDIT FAILURE: %v\n", err)
}

func run(args []string, stdin io.Reader, stdout io.Writer) int {
	fs := flag.NewFlagSet("zipaudit", flag.ContinueOnError)
	fs.SetOutput(os.Stderr)
	chunkSize := fs.Int("chunk", 32768, "feed chunk size in bytes (1 forces single-byte feeding)")
	allowUnsafe := fs.Bool("allow-unsafe-paths", false, "disable built-in traversal/absolute-path rejection")
	if err := fs.Parse(args); err != nil {
		if errors.Is(err, flag.ErrHelp) {
			return 0
		}
		return 2
	}
	if *chunkSize < 1 {
		*chunkSize = 1
	}

	var reader io.Reader = stdin
	if fs.NArg() > 0 && fs.Arg(0) != "-" {
		f, err := os.Open(fs.Arg(0))
		if err != nil {
			fmt.Fprintf(os.Stderr, "zipaudit: open: %v\n", err)
			return 2
		}
		defer f.Close()
		reader = f
	}

	parser := zipstream.NewParser(&auditHandler{out: stdout},
		zipstream.WithStrictPaths(!*allowUnsafe))
	buf := make([]byte, *chunkSize)
	for {
		n, err := reader.Read(buf)
		if n > 0 {
			if feedErr := parser.Feed(buf[:n]); feedErr != nil {
				reportFailure(feedErr)
				return 1
			}
		}
		if err != nil {
			if errors.Is(err, io.EOF) {
				break
			}
			fmt.Fprintf(os.Stderr, "zipaudit: read: %v\n", err)
			return 2
		}
	}
	if err := parser.Finish(); err != nil {
		reportFailure(err)
		return 1
	}
	return 0
}

func main() {
	os.Exit(run(os.Args[1:], os.Stdin, os.Stdout))
}
