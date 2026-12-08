package jsonstream_test

import (
	"errors"
	"math/rand"
	"testing"

	"formal.local/w09-3405b15eb8"
)

func TestRandomBytesNeverPanic(t *testing.T) {
	rng := rand.New(rand.NewSource(987654321))
	oneByte := make([]byte, 1)

	for trial := 0; trial < 5000; trial++ {
		data := make([]byte, rng.Intn(128))
		if _, err := rng.Read(data); err != nil {
			t.Fatal(err)
		}

		extractor := jsonstream.New()
		var err error
		for _, b := range data {
			oneByte[0] = b
			if err = extractor.Feed(oneByte); err != nil {
				break
			}
		}
		if err == nil {
			err = extractor.Close()
		}
		if err != nil {
			var parseErr *jsonstream.ParseError
			if !errors.As(err, &parseErr) {
				t.Fatalf("trial %d: unexpected error type %T: %v", trial, err, err)
			}
			if parseErr.Offset < 0 || parseErr.Offset > int64(len(data)) {
				t.Fatalf("trial %d: offset %d outside stream length %d", trial, parseErr.Offset, len(data))
			}
		}
	}
}

func TestDeepNestingAndLongStringRemainLinearState(t *testing.T) {
	const depth = 2000
	document := make([]byte, 0, depth*4)
	for i := 0; i < depth; i++ {
		document = append(document, '{', '"', 'k', '"', ':')
	}
	document = append(document, '"')
	for i := 0; i < 10000; i++ {
		document = append(document, 'x')
	}
	document = append(document, '"')
	for i := 0; i < depth; i++ {
		document = append(document, '}')
	}

	extractor := jsonstream.New()
	var increments int
	if err := extractor.OnString("$..k", func(_ []byte, _ []byte) {
		increments++
	}); err != nil {
		t.Fatal(err)
	}
	if err := extractor.Feed(document); err != nil {
		t.Fatal(err)
	}
	if err := extractor.Close(); err != nil {
		t.Fatal(err)
	}
	if increments != 10000 {
		t.Fatalf("increments = %d, want 10000", increments)
	}
}
