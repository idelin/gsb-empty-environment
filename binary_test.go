package promql

import (
	"errors"
	"testing"
)

func TestVectorBinaryGroupLeft(t *testing.T) {
	lhs := Vector{
		{Metric: Labels{MetricName: "http_requests_total", "job": "api", "instance": "a", "code": "200"}, T: 100, V: 2},
		{Metric: Labels{MetricName: "http_requests_total", "job": "api", "instance": "a", "code": "500"}, T: 100, V: 3},
	}
	rhs := Vector{
		{Metric: Labels{MetricName: "up", "job": "api", "instance": "a", "version": "1.2"}, T: 100, V: 1},
	}

	got, err := VectorBinary(lhs, rhs, OpMul, VectorMatching{
		On:        []string{"job", "instance"},
		GroupLeft: []string{"version"},
	})
	if err != nil {
		t.Fatal(err)
	}
	if len(got) != 2 {
		t.Fatalf("group_left returned %d samples, want 2: %v", len(got), got)
	}
	for _, sample := range got {
		if sample.Metric.Get("version") != "1.2" {
			t.Fatalf("group label version not copied: %v", sample.Metric)
		}
		if sample.Metric.Has(MetricName) {
			t.Fatalf("multiplication should drop the metric name: %v", sample.Metric)
		}
		if sample.Metric.Get("code") == "200" && sample.V != 2 {
			t.Fatalf("code=200 value = %v, want 2", sample.V)
		}
		if sample.Metric.Get("code") == "500" && sample.V != 3 {
			t.Fatalf("code=500 value = %v, want 3", sample.V)
		}
	}
}

func TestVectorBinaryGroupRight(t *testing.T) {
	lhs := Vector{
		{Metric: Labels{"job": "api", "instance": "a", "limit": "10"}, T: 100, V: 2},
	}
	rhs := Vector{
		{Metric: Labels{"job": "api", "instance": "a", "code": "200"}, T: 100, V: 3},
		{Metric: Labels{"job": "api", "instance": "a", "code": "500"}, T: 100, V: 4},
	}
	got, err := VectorBinary(lhs, rhs, OpMul, VectorMatching{
		On:         []string{"job", "instance"},
		GroupRight: []string{"limit"},
	})
	if err != nil {
		t.Fatal(err)
	}
	if len(got) != 2 {
		t.Fatalf("group_right returned %d samples, want 2: %v", len(got), got)
	}
	values := map[string]float64{}
	for _, sample := range got {
		if sample.Metric.Get("limit") != "10" {
			t.Fatalf("group label limit not copied: %v", sample.Metric)
		}
		values[sample.Metric.Get("code")] = sample.V
	}
	if values["200"] != 6 || values["500"] != 8 {
		t.Fatalf("group_right values = %v, want 200:6 500:8", values)
	}
}

func TestVectorBinaryManyToManyConflict(t *testing.T) {
	lhs := Vector{
		{Metric: Labels{"job": "api", "instance": "a"}, V: 2},
		{Metric: Labels{"job": "api", "instance": "a", "code": "500"}, V: 3},
	}
	rhs := Vector{
		{Metric: Labels{"job": "api"}, V: 1},
	}
	_, err := VectorBinary(lhs, rhs, OpAdd, VectorMatching{On: []string{"job"}})
	if !errors.Is(err, ErrManyToManyMatching) {
		t.Fatalf("error = %v, want ErrManyToManyMatching", err)
	}
}

func TestVectorBinaryDuplicateOneSideIsRejected(t *testing.T) {
	lhs := Vector{
		{Metric: Labels{"job": "api", "instance": "a"}, V: 2},
	}
	rhs := Vector{
		{Metric: Labels{"job": "api", "instance": "a", "version": "1"}, V: 1},
		{Metric: Labels{"job": "api", "instance": "a", "version": "2"}, V: 1},
	}
	_, err := VectorBinary(lhs, rhs, OpAdd, VectorMatching{
		On:        []string{"job", "instance"},
		GroupLeft: []string{"version"},
	})
	if !errors.Is(err, ErrManyToManyMatching) {
		t.Fatalf("error = %v, want ErrManyToManyMatching", err)
	}
}

func TestVectorBinaryOneToOneOnProjection(t *testing.T) {
	lhs := Vector{
		{Metric: Labels{"job": "api", "instance": "a", "code": "200"}, V: 6},
	}
	rhs := Vector{
		{Metric: Labels{"job": "api", "instance": "a", "other": "ignored"}, V: 2},
	}
	got, err := VectorBinary(lhs, rhs, OpDiv, VectorMatching{On: []string{"job", "instance"}})
	if err != nil {
		t.Fatal(err)
	}
	if len(got) != 1 || got[0].V != 3 {
		t.Fatalf("result = %v, want one sample with value 3", got)
	}
	want := Labels{"job": "api", "instance": "a"}
	if !got[0].Metric.Equal(want) {
		t.Fatalf("labels = %v, want %v", got[0].Metric, want)
	}
}

func TestVectorBinarySetOperation(t *testing.T) {
	lhs := Vector{{Metric: Labels{MetricName: "a", "job": "api"}, V: 1}}
	rhs := Vector{{Metric: Labels{MetricName: "b", "job": "api"}, V: 2}}
	got, err := VectorBinary(lhs, rhs, OpAnd, VectorMatching{})
	if err != nil {
		t.Fatal(err)
	}
	if len(got) != 1 || got[0].Metric.Get(MetricName) != "a" {
		t.Fatalf("and result = %v, want lhs sample", got)
	}
}
