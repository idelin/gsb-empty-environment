package jsonstream_test

import (
	"fmt"
	"strings"

	"formal.local/w09-3405b15eb8"
)

func ExampleExtractor_OnString() {
	extractor := jsonstream.New()
	var decoded strings.Builder

	err := extractor.OnString("$.message", func(path []byte, delta []byte) {
		_ = path
		decoded.Write(delta)
	})
	if err != nil {
		panic(err)
	}

	for _, chunk := range []string{
		`{"mes`,
		`sage":"hello `,
		`\uD83D`,
		`\uDE`,
		`00"}`,
	} {
		if err := extractor.Feed([]byte(chunk)); err != nil {
			panic(err)
		}
	}
	if err := extractor.Close(); err != nil {
		panic(err)
	}

	fmt.Println(decoded.String())
	// Output: hello 😀
}
