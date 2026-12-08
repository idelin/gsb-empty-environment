package lexer_test

import (
	"fmt"

	lexer "formal.local/w09-d506013efe"
)

func ExampleLex() {
	toks, err := lexer.LexString("a {{- b -}} c")
	if err != nil {
		panic(err)
	}
	for _, tok := range toks {
		fmt.Printf("%s %q [%d:%d]\n", tok.Kind, tok.Text, tok.Start, tok.End)
	}
	// Output:
	// text "a" [0:1]
	// variable "{{- b -}}" [2:11]
	// text "c" [12:13]
}
