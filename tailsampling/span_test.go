package tailsampling

import (
	"testing"
	"time"
)

// TestSpanCloneIsolation ensures the engine owns an independent attribute
// tree: mutating the caller's map (including nested maps/slices) after Ingest
// must not change buffered or emitted data.
func TestSpanCloneIsolation(t *testing.T) {
	clock := NewFakeClock(testBase)
	cfg := Config{DecisionWait: time.Second, SamplingRatio: 0, SampleErrors: true}
	eng, rec := newTestEngine(t, clock, cfg)

	attrs := map[string]any{
		"service.name": "pay",
		"nested":       map[string]any{"code": 500},
		"tags":         []string{"a", "b"},
	}
	span := Span{
		TraceID: "clone-trace", SpanID: "s1",
		StartTime: testBase, EndTime: testBase.Add(time.Millisecond),
		Status:     StatusError,
		Attributes: attrs,
	}
	eng.Ingest(span)

	// Mutate every level of the caller's attribute tree after ingestion.
	attrs["service.name"] = "mutated"
	attrs["extra"] = "added"
	attrs["nested"].(map[string]any)["code"] = 200
	attrs["tags"].([]string)[0] = "mutated-tag"

	clock.Advance(time.Second)
	eng.ProcessDue(clock.Now())

	emitted := rec.SpansFor("clone-trace")
	if len(emitted) != 1 {
		t.Fatalf("emitted spans=%d want 1", len(emitted))
	}
	got := emitted[0].Attributes
	if got["service.name"] != "pay" {
		t.Errorf("string attr leaked mutation: %v", got["service.name"])
	}
	if _, exists := got["extra"]; exists {
		t.Error("new key added by caller leaked into engine copy")
	}
	nested, ok := got["nested"].(map[string]any)
	if !ok || nested["code"] != 500 {
		t.Errorf("nested map not deep-copied: %#v", got["nested"])
	}
	tags, ok := got["tags"].([]string)
	if !ok || len(tags) != 2 || tags[0] != "a" {
		t.Errorf("slice not copied: %#v", got["tags"])
	}
}

// TestAttributeValueNumericNormalization pins cross-numeric-kind matching.
func TestAttributeValueNumericNormalization(t *testing.T) {
	cases := []struct {
		got, want any
		equal     bool
	}{
		{int(500), int64(500), true},
		{int64(500), float64(500), true},
		{float64(500.5), int(500), false},
		{uint32(7), int32(7), true},
		{"500", 500, false},
		{"pay", "pay", true},
		{true, true, true},
		{true, false, false},
	}
	for _, tc := range cases {
		if got := attributeValuesEqual(tc.got, tc.want); got != tc.equal {
			t.Errorf("attributeValuesEqual(%#v, %#v)=%v want %v", tc.got, tc.want, got, tc.equal)
		}
	}
}

// TestSpanDurationAndSize sanity-checks the accounting primitives used by the
// memory cap.
func TestSpanDurationAndSize(t *testing.T) {
	zero := Span{}
	if d := zero.Duration(); d != 0 {
		t.Errorf("zero span duration=%v want 0", d)
	}
	inverted := Span{StartTime: testBase.Add(time.Second), EndTime: testBase}
	if d := inverted.Duration(); d != 0 {
		t.Errorf("inverted span duration=%v want 0", d)
	}
	normal := Span{StartTime: testBase, EndTime: testBase.Add(250 * time.Millisecond)}
	if d := normal.Duration(); d != 250*time.Millisecond {
		t.Errorf("normal duration=%v", d)
	}
	if size := SpanByteSize(&normal); size <= spanBaseBytes {
		t.Errorf("SpanByteSize=%d should exceed base overhead", size)
	}
	withAttrs := SpanByteSize(&Span{
		TraceID: "t", Attributes: map[string]any{"k": "v", "n": 3},
	})
	withoutAttrs := SpanByteSize(&Span{TraceID: "t"})
	if withAttrs <= withoutAttrs {
		t.Errorf("attributes must increase estimated size: with=%d without=%d", withAttrs, withoutAttrs)
	}
}
