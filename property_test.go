package jsonstream_test

import (
	"encoding/json"
	"fmt"
	"math/rand"
	"reflect"
	"sort"
	"strings"
	"testing"
)

func TestRandomValidJSONMatchesStandardDecoder(t *testing.T) {
	rng := rand.New(rand.NewSource(0x5EED2026))

	for trial := 0; trial < 200; trial++ {
		original := randomJSONValue(rng, 0, 5)
		raw, err := json.Marshal(original)
		if err != nil {
			t.Fatalf("marshal random value: %v", err)
		}

		var expectedRoot any
		if err := json.Unmarshal(raw, &expectedRoot); err != nil {
			t.Fatalf("standard unmarshal: %v", err)
		}
		expectedStrings := map[string]string{}
		expectedScalars := map[string]any{}
		collectExpectedPaths("$", expectedRoot, expectedStrings, expectedScalars)
		expectedNonEmptyStrings := map[string]string{}
		for path, value := range expectedStrings {
			if value != "" {
				expectedNonEmptyStrings[path] = value
			}
		}

		recorder := &eventRecorder{}
		extractor := newCatchAllExtractor(t, recorder)
		chunks := randomChunks(raw, int64(trial+1), 1+rng.Intn(15))
		for _, chunk := range chunks {
			if err := extractor.Feed(chunk); err != nil {
				t.Fatalf("trial %d Feed %q: %v", trial, chunk, err)
			}
		}
		if err := extractor.Close(); err != nil {
			t.Fatalf("trial %d Close: %v", trial, err)
		}

		gotStrings := map[string]string{}
		gotScalars := map[string]any{}
		for _, event := range recorder.events {
			switch event.Kind {
			case "string":
				gotStrings[event.Path] += event.Text
			case "scalar":
				gotScalars[event.Path] = event.Value
			}
		}

		if !reflect.DeepEqual(gotStrings, expectedNonEmptyStrings) {
			t.Fatalf("trial %d string mismatch\nraw=%s\ngot=%#v\nwant=%#v",
				trial, raw, gotStrings, expectedNonEmptyStrings)
		}
		for path, value := range expectedStrings {
			if value == "" {
				if _, ok := gotStrings[path]; ok {
					t.Fatalf("trial %d empty string %q produced rune increments", trial, path)
				}
			}
		}
		if !reflect.DeepEqual(gotScalars, expectedScalars) {
			t.Fatalf("trial %d scalar mismatch\nraw=%s\ngot=%#v\nwant=%#v",
				trial, raw, gotScalars, expectedScalars)
		}
	}
}

func randomJSONValue(rng *rand.Rand, depth, maxDepth int) any {
	if depth >= maxDepth {
		return randomJSONLeaf(rng)
	}
	switch rng.Intn(7) {
	case 0:
		return rng.Int63n(10000) - 5000
	case 1:
		return float64(rng.Intn(10000))/10 + rng.Float64()
	case 2:
		return rng.Intn(2) == 0
	case 3:
		return nil
	case 4:
		return randomJSONString(rng)
	case 5:
		length := rng.Intn(5)
		array := make([]any, length)
		for i := range array {
			array[i] = randomJSONValue(rng, depth+1, maxDepth)
		}
		return array
	default:
		length := 1 + rng.Intn(5)
		object := make(map[string]any, length)
		keyStyles := []string{"field", "field-name", "字段", "dot.key", "k$"}
		for i := 0; i < length; i++ {
			key := fmt.Sprintf("%s_%d_%d", keyStyles[rng.Intn(len(keyStyles))], i, rng.Intn(1000))
			object[key] = randomJSONValue(rng, depth+1, maxDepth)
		}
		return object
	}
}

func randomJSONLeaf(rng *rand.Rand) any {
	switch rng.Intn(5) {
	case 0:
		return rng.Int63n(1000)
	case 1:
		return rng.Float64() * 100
	case 2:
		return rng.Intn(2) == 0
	case 3:
		return nil
	default:
		return randomJSONString(rng)
	}
}

func randomJSONString(rng *rand.Rand) string {
	runes := []rune{
		'a', 'b', 'c', '0', '1', ' ', '.', '-', '_', '$',
		'"', '\\', '\n', '\t', '\r',
		'é', '世', '界', '😀', '𝄞', '🙂',
	}
	length := rng.Intn(16)
	var builder strings.Builder
	for i := 0; i < length; i++ {
		builder.WriteRune(runes[rng.Intn(len(runes))])
	}
	return builder.String()
}

func collectExpectedPaths(path string, value any, strings map[string]string, scalars map[string]any) {
	switch typed := value.(type) {
	case string:
		strings[path] = typed
	case map[string]any:
		keys := make([]string, 0, len(typed))
		for key := range typed {
			keys = append(keys, key)
		}
		sort.Strings(keys)
		for _, key := range keys {
			collectExpectedPaths(path+"."+key, typed[key], strings, scalars)
		}
	case []any:
		for index, child := range typed {
			collectExpectedPaths(fmt.Sprintf("%s[%d]", path, index), child, strings, scalars)
		}
	case nil:
		scalars[path] = nil
	case bool:
		scalars[path] = typed
	case float64:
		scalars[path] = typed
	default:
		panic(fmt.Sprintf("unexpected decoded type %T", value))
	}
}
