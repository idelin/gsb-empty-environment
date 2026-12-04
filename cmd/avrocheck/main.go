// Command avrocheck is a small gateway-side CLI wrapper around the avrosec
// static scanner. It reads one Avro OCF file and prints the security report.
package main

import (
	"fmt"
	"os"

	"formal.local/w05-a153db41f5/avrosec"
)

func main() {
	if len(os.Args) != 2 {
		fmt.Fprintf(os.Stderr, "usage: avrocheck <file.avro>\n")
		os.Exit(2)
	}

	payload, err := os.ReadFile(os.Args[1])
	if err != nil {
		fmt.Fprintf(os.Stderr, "read %s: %v\n", os.Args[1], err)
		os.Exit(2)
	}

	report := avrosec.Scan(payload)
	fmt.Printf("file=%s bytes=%d magic_ok=%v codec=%q blocks=%d valid=%v\n",
		os.Args[1], report.Bytes, report.MagicOK, report.Codec, len(report.Blocks), report.OK())
	for _, block := range report.Blocks {
		fmt.Printf("  block[%d] count=%d size=%d sync_ok=%v inspected=%v sampled=%d\n",
			block.Index, block.Count, block.Size, block.SyncOK, block.BodyInspected, block.RecordsSampled)
	}
	for _, finding := range report.Findings {
		fmt.Printf("  [%s] severity=%d %s\n", finding.Code, finding.Severity, finding.Message)
	}

	if !report.OK() {
		os.Exit(1)
	}
}
