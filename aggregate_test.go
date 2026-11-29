package promql

import (
	"math"
	"testing"
)

func promqlTestSampleMap(v Vector) map[string]Sample {
	out := make(map[string]Sample, len(v))
	for _, sample := range v {
		out[sample.Metric.Canonical()] = sample
	}
	return out
}

func TestAggregateByAndWithout(t *testing.T) {
	vector := Vector{
		{Metric: Labels{MetricName: "http_requests_total", "job": "api", "instance": "a"}, T: 100, V: 2},
		{Metric: Labels{MetricName: "http_requests_total", "job": "api", "instance": "b"}, T: 100, V: 3},
		{Metric: Labels{MetricName: "http_requests_total", "job": "web", "instance": "c"}, T: 100, V: 5},
	}

	sumByJob, err := Aggregate(vector, Aggregation{Op: AggSum, By: []string{"job"}})
	if err != nil {
		t.Fatal(err)
	}
	got := promqlTestSampleMap(sumByJob)
	if len(got) != 2 {
		t.Fatalf("sum by job returned %d groups, want 2: %v", len(got), sumByJob)
	}
	if value := got[Labels{"job": "api"}.Canonical()].V; !promqlTestAlmostEqual(value, 5) {
		t.Fatalf("api sum = %v, want 5", value)
	}
	if value := got[Labels{"job": "web"}.Canonical()].V; !promqlTestAlmostEqual(value, 5) {
		t.Fatalf("web sum = %v, want 5", value)
	}

	avgByJob, err := Aggregate(vector, Aggregation{Op: AggAvg, By: []string{"job"}})
	if err != nil {
		t.Fatal(err)
	}
	got = promqlTestSampleMap(avgByJob)
	if value := got[Labels{"job": "api"}.Canonical()].V; !promqlTestAlmostEqual(value, 2.5) {
		t.Fatalf("api avg = %v, want 2.5", value)
	}

	sumWithoutInstance, err := Aggregate(vector, Aggregation{Op: AggSum, Without: []string{"instance"}})
	if err != nil {
		t.Fatal(err)
	}
	for _, sample := range sumWithoutInstance {
		if sample.Metric.Has(MetricName) {
			t.Fatalf("without aggregation retained metric name: %v", sample.Metric)
		}
		if sample.Metric.Has("instance") {
			t.Fatalf("without aggregation retained instance: %v", sample.Metric)
		}
	}
}

func TestAggregateCountMinMaxAndMetricNameRetention(t *testing.T) {
	vector := Vector{
		{Metric: Labels{MetricName: "m", "job": "api"}, V: 5},
		{Metric: Labels{MetricName: "m", "job": "api"}, V: 3},
		{Metric: Labels{MetricName: "m", "job": "web"}, V: 9},
	}

	count, err := Aggregate(vector, Aggregation{Op: AggCount, By: []string{"job"}})
	if err != nil {
		t.Fatal(err)
	}
	got := promqlTestSampleMap(count)
	if value := got[Labels{"job": "api"}.Canonical()].V; value != 2 {
		t.Fatalf("api count = %v, want 2", value)
	}

	min, err := Aggregate(vector, Aggregation{Op: AggMin, By: []string{"job"}})
	if err != nil {
		t.Fatal(err)
	}
	if value := promqlTestSampleMap(min)[Labels{"job": "api"}.Canonical()].V; value != 3 {
		t.Fatalf("api min = %v, want 3", value)
	}

	max, err := Aggregate(vector, Aggregation{Op: AggMax, By: []string{"job"}})
	if err != nil {
		t.Fatal(err)
	}
	if value := promqlTestSampleMap(max)[Labels{"job": "api"}.Canonical()].V; value != 5 {
		t.Fatalf("api max = %v, want 5", value)
	}

	byName, err := Aggregate(vector, Aggregation{Op: AggSum, By: []string{MetricName}})
	if err != nil {
		t.Fatal(err)
	}
	if len(byName) != 1 || byName[0].Metric.Get(MetricName) != "m" {
		t.Fatalf("by(__name__) should retain the metric name: %v", byName)
	}
}

func TestMinMaxIgnoreNaNSamples(t *testing.T) {
	vector := Vector{
		{Metric: Labels{"job": "api"}, V: math.NaN()},
		{Metric: Labels{"job": "api"}, V: 4},
		{Metric: Labels{"job": "web"}, V: 7},
		{Metric: Labels{"job": "web"}, V: math.NaN()},
	}
	min, err := Aggregate(vector, Aggregation{Op: AggMin, By: []string{"job"}})
	if err != nil {
		t.Fatal(err)
	}
	got := promqlTestSampleMap(min)
	if value := got[Labels{"job": "api"}.Canonical()].V; value != 4 {
		t.Fatalf("min ignoring NaN = %v, want 4", value)
	}
	if value := got[Labels{"job": "web"}.Canonical()].V; value != 7 {
		t.Fatalf("min ignoring trailing NaN = %v, want 7", value)
	}
}

func TestTopKRetainsOriginalLabels(t *testing.T) {
	vector := Vector{
		{Metric: Labels{MetricName: "http_requests_total", "job": "api", "instance": "a"}, T: 100, V: 2},
		{Metric: Labels{MetricName: "http_requests_total", "job": "api", "instance": "b"}, T: 100, V: 3},
		{Metric: Labels{MetricName: "http_requests_total", "job": "web", "instance": "c"}, T: 100, V: 5},
	}
	top, err := Aggregate(vector, Aggregation{Op: AggTopK, K: 1, By: []string{"job"}})
	if err != nil {
		t.Fatal(err)
	}
	if len(top) != 2 {
		t.Fatalf("topk returned %d samples, want 2", len(top))
	}
	got := promqlTestSampleMap(top)
	api := got[Labels{MetricName: "http_requests_total", "job": "api", "instance": "b"}.Canonical()]
	if api.V != 3 || !api.Metric.Has(MetricName) {
		t.Fatalf("topk did not retain the original api sample: %v", api)
	}
	web := got[Labels{MetricName: "http_requests_total", "job": "web", "instance": "c"}.Canonical()]
	if web.V != 5 {
		t.Fatalf("topk web = %v, want 5", web.V)
	}
}

func TestAggregateRejectsByAndWithoutTogether(t *testing.T) {
	_, err := Aggregate(nil, Aggregation{Op: AggSum, By: []string{"job"}, Without: []string{"instance"}})
	if err == nil {
		t.Fatal("expected by/without conflict error")
	}
}
