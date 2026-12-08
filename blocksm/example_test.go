package blocksm_test

import (
	"fmt"

	"formal.local/w09-88dbbdd1b0/blocksm"
)

func ExampleParser_streaming() {
	var events []blocksm.Event
	p := blocksm.NewParser(blocksm.WithEventHandler(func(ev blocksm.Event) {
		events = append(events, ev)
	}))

	// Chunks can be any size; the result is independent of the split points.
	for _, chunk := range []string{"# Title\n\n", "````\n", "```\n", "x\n", "```\n", "````\n"} {
		p.WriteString(chunk)
	}
	p.Close()

	root := blocksm.BuildTree(events, nil)
	for _, n := range root.Children {
		fmt.Println(n.Kind)
	}
	// Output:
	// heading
	// fenced_code
}

func ExampleParser_openTail() {
	p := blocksm.NewParser()
	p.WriteString("1. first\n2. second item still streaming")

	// The uncommitted tail exposes the open list/item/leaf without the parser
	// retaining any already committed history.
	tail := p.OpenTail()
	fmt.Println("tail events:", len(tail))
	p.Close()
	// Output:
	// tail events: 1
}
