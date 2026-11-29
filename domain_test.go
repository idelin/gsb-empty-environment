package dynamicfilter

import (
	"math"
	"testing"
)

func TestDiscreteUnionIntersectAndNull(t *testing.T) {
	left := Discrete(KindInt64, Int64(1), Int64(2), Null())
	right := RangeSet(KindInt64, RangeBetween(Int64(2), Int64(4), true, false))

	union := left.Union(right)
	for _, value := range []Value{Int64(1), Int64(2), Int64(3), Null()} {
		if !union.Contains(value) {
			t.Fatalf("union must contain %v: %s", value, union)
		}
	}
	if union.Contains(Int64(4)) {
		t.Fatalf("union must not contain the exclusive upper bound: %s", union)
	}

	intersection := left.Intersect(Discrete(KindInt64, Int64(2), Int64(3), Null()))
	if !intersection.Contains(Int64(2)) || !intersection.Contains(Null()) {
		t.Fatalf("intersection lost values: %s", intersection)
	}
	if intersection.Contains(Int64(1)) || intersection.Contains(Int64(3)) {
		t.Fatalf("intersection retained non-shared values: %s", intersection)
	}
}

func TestRangeNormalizationAndIntersection(t *testing.T) {
	domain := RangeSet(KindInt64,
		RangeBetween(Int64(10), Int64(20), true, false),
		RangeBetween(Int64(1), Int64(5), true, true),
		RangeBetween(Int64(5), Int64(10), true, false),
	)
	ranges := domain.Ranges()
	if len(ranges) != 1 {
		t.Fatalf("expected one merged range, got %s", domain)
	}
	if !ranges[0].Low.Inclusive || !ranges[0].Low.Value.Equal(Int64(1)) {
		t.Fatalf("unexpected normalized lower bound: %+v", ranges[0].Low)
	}
	if ranges[0].High.Inclusive || !ranges[0].High.Value.Equal(Int64(20)) {
		t.Fatalf("unexpected normalized upper bound: %+v", ranges[0].High)
	}

	intersection := domain.Intersect(RangeSet(KindInt64, RangeBetween(Int64(4), Int64(12), false, true)))
	if intersection.Contains(Int64(4)) || !intersection.Contains(Int64(5)) || !intersection.Contains(Int64(10)) {
		t.Fatalf("unexpected range intersection: %s", intersection)
	}
	if intersection.Contains(Int64(20)) {
		t.Fatalf("range intersection exceeded bounds: %s", intersection)
	}
}

func TestFloatAndStringDomains(t *testing.T) {
	floats := Discrete(KindFloat64, Float64(math.Copysign(0, -1)), Float64(0), Float64(1.5))
	if len(floats.Values()) != 2 {
		t.Fatalf("-0 and +0 must deduplicate, got %s", floats)
	}
	nan := Discrete(KindFloat64, Float64(math.NaN()))
	if !nan.Contains(Float64(math.NaN())) {
		t.Fatalf("NaN domain must contain NaN: %s", nan)
	}

	stringsDomain := Discrete(KindString, String("z"), String("a"), String("m"))
	if got := stringsDomain.Values(); len(got) != 3 || got[0].String != "a" || got[2].String != "z" {
		t.Fatalf("string values must be sorted: %+v", got)
	}
	if !stringsDomain.Contains(String("m")) || stringsDomain.Contains(String("b")) {
		t.Fatalf("unexpected string membership: %s", stringsDomain)
	}
}

func TestWideningIsLosslessAndByteFallbackIsAll(t *testing.T) {
	values := make([]Value, 0, 1001)
	for i := int64(0); i < 1000; i++ {
		values = append(values, Int64(((i*7919)%100000)-50000))
	}
	values = append(values, Null())
	domain := Discrete(KindInt64, values...)

	widened := domain.Compact(10, 0)
	if widened.Kind() != DomainRanges {
		t.Fatalf("expected range widening, got %s", widened)
	}
	for _, value := range values {
		if !widened.Contains(value) {
			t.Fatalf("widening lost value %v; domain=%s", value, widened)
		}
	}

	fallback := domain.Compact(10, 1)
	if !fallback.IsAll() {
		t.Fatalf("byte-budget overflow must fall back to ALL, got %s", fallback)
	}
	for _, value := range values {
		if !fallback.Contains(value) {
			t.Fatalf("ALL fallback lost value %v", value)
		}
	}

	empty := None(KindString).Compact(0, 1)
	if !empty.IsNone() {
		t.Fatalf("NONE must never be widened by the byte fallback, got %s", empty)
	}
}

func TestDomainAllAndNullOnly(t *testing.T) {
	all := All(KindInt64)
	if !all.AllowsNull() || !all.Contains(Int64(42)) {
		t.Fatalf("ALL must allow every value including NULL: %s", all)
	}
	if all.Contains(String("wrong type")) {
		t.Fatalf("typed ALL must not claim values of another type: %s", all)
	}

	nonNullAll := all.WithoutNull()
	if nonNullAll.AllowsNull() || nonNullAll.IsNone() || !nonNullAll.Contains(Int64(42)) {
		t.Fatalf("ALL without NULL must be non-null unbounded: %s", nonNullAll)
	}

	nullOnly := NullOnly(KindInt64)
	if !nullOnly.Contains(Null()) || nullOnly.Contains(Int64(1)) {
		t.Fatalf("unexpected NULL-only domain: %s", nullOnly)
	}
	if !nonNullAll.Intersect(nullOnly).IsNone() {
		t.Fatal("non-null ALL intersected with NULL-only must be NONE")
	}
}
