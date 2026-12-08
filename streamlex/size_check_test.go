package streamlex

import (
	"testing"
	"unsafe"
)

func TestLexerSize(t *testing.T) {
	var l Lexer
	sz := unsafe.Sizeof(l)
	t.Logf("Lexer size = %d bytes (%.1f KiB)", sz, float64(sz)/1024)
	if sz > 64*1024 {
		t.Fatalf("Lexer %d exceeds 64 KiB", sz)
	}
}
