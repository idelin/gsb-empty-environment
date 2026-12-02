package datalog

import (
	"fmt"
	"strings"
	"testing"
)

func BenchmarkSemiNaiveChain(b *testing.B) {
	const n = 200
	var sb strings.Builder
	for i := 0; i < n; i++ {
		fmt.Fprintf(&sb, "edge(%d, %d).\n", i, i+1)
	}
	sb.WriteString("path(X, Y) :- edge(X, Y).\n")
	sb.WriteString("path(X, Y) :- edge(X, Z), path(Z, Y).\n")
	prog, _ := ParseProgram(sb.String())
	c, _ := prog.Compile()
	b.ResetTimer()
	for i := 0; i < b.N; i++ {
		if _, _, err := c.Eval(nil); err != nil {
			b.Fatal(err)
		}
	}
}
