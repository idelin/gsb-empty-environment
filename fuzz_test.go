package kdl

import (
	"math/rand"
	"testing"
)

func FuzzParserStreamingNoCrash(f *testing.F) {
	seeds := []string{
		"",
		"node",
		"node a b c",
		"(type)node (value)\"x\" key=(t)1 a=1 a=2",
		"/* nested /* deep */ still */ end",
		"// line\nnode /-\n",
		"node /-arg \"kept\" /-k=1 /-{\n child\n}",
		"raw #\"a\\\"b\"# ##\"x\"##",
		"multi \"\"\"\n  a\n  b\n  \"\"\"",
		"bad \"\"\"\n a\n  \"\"\"",
		"cont a \\\n  b",
		"node \\x",
		"parent { child",
		"node \"unterminated",
		"/* unclosed /* nested */",
		"café_Ω 日本語 #true #-inf 0xZZ 1__2",
	}
	for _, seed := range seeds {
		f.Add([]byte(seed))
	}

	f.Fuzz(func(t *testing.T, data []byte) {
		_ = Parse(data, func(Event) {})

		byteParser := NewParser(func(Event) {})
		for _, b := range data {
			_ = byteParser.Feed([]byte{b})
		}
		_ = byteParser.Close()

		text := string(data)
		for _, size := range []int{1, 2, 3, 7, 16, 64, 257} {
			parser := NewParser(func(Event) {})
			for _, chunk := range fixedChunks(text, size) {
				_ = parser.Feed(chunk)
			}
			_ = parser.Close()
		}

		rngSeed := int64(len(data))
		if len(data) > 0 {
			rngSeed += int64(data[0])
		}
		rng := rand.New(rand.NewSource(rngSeed))
		parser := NewParser(func(Event) {})
		for start := 0; start < len(data); {
			size := 1 + rng.Intn(128)
			end := start + size
			if end > len(data) {
				end = len(data)
			}
			_ = parser.Feed(data[start:end])
			start = end
		}
		_ = parser.Close()
	})
}

func TestFuzzSeedCorpusCompiles(t *testing.T) {
	seeds := []string{
		equivalenceCorpus,
		"node \"\"\"\n  ok\n bad\n  \"\"\"",
		"/* /* */",
		"node foo \\x",
		"node /-\n",
	}
	for _, seed := range seeds {
		_ = Parse([]byte(seed), func(Event) {})
		for _, size := range []int{1, 3, 17} {
			_ = ParseChunks(fixedChunks(seed, size), func(Event) {})
		}
	}
}
