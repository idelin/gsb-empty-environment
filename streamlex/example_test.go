package streamlex_test

import (
	"fmt"

	"formal.local/w09-424596a9cc/streamlex"
)

func Example() {
	src := []byte(`service "edge" {
  region = "cn-\u4e2d"
  note   = <<EOT
hello
EOT
}
`)

	l := streamlex.New(func(ev streamlex.Event) {
		switch ev.Kind {
		case streamlex.EvBlockOpen:
			fmt.Printf("open %s @%d:%d\n", ev.Text, ev.Begin.Line, ev.Begin.Column)
		case streamlex.EvKey:
			fmt.Printf("key %s\n", ev.Text)
		case streamlex.EvLiteral:
			fmt.Printf("literal %q\n", ev.Text)
		case streamlex.EvBlockClose:
			fmt.Println("close block")
		}
	})

	// feed the stream one byte at a time; arbitrary chunks are equivalent
	for _, b := range src {
		if _, err := l.Write([]byte{b}); err != nil {
			panic(err)
		}
	}
	if err := l.End(); err != nil {
		panic(err)
	}
	// Output:
	// open service @1:1
	// key region
	// literal "cn-中"
	// key note
	// literal "hello"
	// literal "\n"
	// close block
}
