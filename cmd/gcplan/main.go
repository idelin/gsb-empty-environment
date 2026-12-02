// Command gcplan runs the deduplication-aware GC planner on a JSON input and
// prints the optimal Plan as JSON. It is a thin executable wrapper around the
// importable gcplan package; the package itself is the primary deliverable.
//
// Input JSON:
//
//	{
//	  "capacity": 100,
//	  "budget": 99,
//	  "live": ["a", "b"],
//	  "containers": [
//	    {"blocks": [{"fingerprint": "a", "size_bytes": 50}]}
//	  ]
//	}
//
// Use -input path.json; with no -input the document is read from stdin.
package main

import (
	"encoding/json"
	"flag"
	"fmt"
	"io"
	"os"

	"prescreen.local/ps-894697aae3"
)

type jsonInput struct {
	Capacity   int64              `json:"capacity"`
	Budget     int64              `json:"budget"`
	Live       []string           `json:"live"`
	Containers []gcplan.Container `json:"containers"`
}

func main() {
	inputPath := flag.String("input", "", "path to the JSON input file (default: read stdin)")
	flag.Parse()

	raw, err := readInput(*inputPath)
	if err != nil {
		fatal(err)
	}

	var document jsonInput
	if err := json.Unmarshal(raw, &document); err != nil {
		fatal(fmt.Errorf("invalid input JSON: %w", err))
	}

	input := gcplan.Input{
		Capacity:   document.Capacity,
		Budget:     document.Budget,
		Containers: document.Containers,
		Live:       gcplan.LiveSet(document.Live...),
	}

	plan, err := gcplan.Solve(input)
	if err != nil {
		fatal(err)
	}

	output, err := json.MarshalIndent(plan, "", "  ")
	if err != nil {
		fatal(err)
	}
	if _, err := os.Stdout.Write(append(output, '\n')); err != nil {
		fatal(err)
	}
}

func readInput(path string) ([]byte, error) {
	if path != "" {
		data, err := os.ReadFile(path)
		if err != nil {
			return nil, err
		}
		return data, nil
	}
	return io.ReadAll(os.Stdin)
}

func fatal(err error) {
	// Library errors already carry the "gcplan:" prefix; CLI-level wrap
	// errors carry their own context.
	fmt.Fprintln(os.Stderr, err)
	os.Exit(1)
}
