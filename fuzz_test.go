package sparql

import "testing"

func FuzzParserNoPanic(f *testing.F) {
	f.Add([]byte(richScript))
	f.Add([]byte("PREFIX ex: <http://example.org/ns#> SELECT ?x WHERE { ?x ex:?y }"))
	f.Add([]byte(`"""broken \uZZ quote`))
	f.Add([]byte("\\U0000D800"))

	f.Fuzz(func(t *testing.T, data []byte) {
		parser := NewParser(&CollectingHandler{})
		if _, err := parser.Write(data); err != nil {
			_ = parser.Close()
			return
		}
		_ = parser.Close()

		if len(data) > 1 {
			split := len(data) / 2
			chunked := NewParser(&CollectingHandler{})
			if _, err := chunked.Write(data[:split]); err == nil {
				_, _ = chunked.Write(data[split:])
			}
			_ = chunked.Close()
		}
	})
}
