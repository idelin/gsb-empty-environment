package selectorindex_test

import (
	"fmt"
	"testing"

	"prescreen.local/ps-de41e7bc96/selectorindex"
)

func BenchmarkQueryLabelInvertedIndex(b *testing.B) {
	engine := selectorindex.NewEngine()
	const objectCount = 10000
	for i := 0; i < objectCount; i++ {
		object := selectorindex.NewFlatObject(
			fmt.Sprintf("obj-%05d", i),
			map[string]string{
				"app":  fmt.Sprintf("app-%d", i%100),
				"tier": []string{"front", "back", "stable"}[i%3],
				"zone": fmt.Sprintf("zone-%d", i%10),
			},
			map[string]string{"status.phase": []string{"Running", "Pending"}[i%2]},
		)
		if _, err := engine.UpsertObject(object); err != nil {
			b.Fatal(err)
		}
	}
	selector := selectorindex.MustParseSelector("app=app-42,tier in (front,back)", "status.phase=Running")

	b.ReportAllocs()
	b.ResetTimer()
	for i := 0; i < b.N; i++ {
		ids := engine.QueryIDs(selector)
		if len(ids) == 0 {
			b.Fatal("expected candidates")
		}
	}
}

func BenchmarkRouteMutationToThousandSubscriptions(b *testing.B) {
	const objectCount = 10000
	const groupCount = 50
	const watchersPerGroup = 20

	engine := selectorindex.NewEngine()
	for group := 0; group < groupCount; group++ {
		selector := selectorindex.MustParseSelector(fmt.Sprintf("app=app-%d", group), "")
		for replica := 0; replica < watchersPerGroup; replica++ {
			id := fmt.Sprintf("w-%02d-%02d", group, replica)
			if err := engine.Subscribe(id, selector, nil); err != nil {
				b.Fatal(err)
			}
		}
	}
	for i := 0; i < objectCount; i++ {
		object := selectorindex.NewFlatObject(
			fmt.Sprintf("obj-%05d", i),
			map[string]string{"app": fmt.Sprintf("app-%d", i%groupCount)},
			nil,
		)
		if _, err := engine.UpsertObject(object); err != nil {
			b.Fatal(err)
		}
	}

	objectID := "obj-00000"
	b.ReportAllocs()
	b.ResetTimer()
	for i := 0; i < b.N; i++ {
		group := 0
		if i%2 == 0 {
			group = 1
		}
		object := selectorindex.NewFlatObject(objectID, map[string]string{
			"app":      fmt.Sprintf("app-%d", group),
			"revision": fmt.Sprintf("rev-%d", i),
		}, nil)
		events, err := engine.UpsertObject(object)
		if err != nil {
			b.Fatal(err)
		}
		if len(events) != watchersPerGroup*2 {
			b.Fatalf("events = %d, want %d", len(events), watchersPerGroup*2)
		}
	}
}

func BenchmarkLinearFullScanTruth(b *testing.B) {
	const objectCount = 10000
	objects := make([]*selectorindex.Object, objectCount)
	for i := 0; i < objectCount; i++ {
		objects[i] = selectorindex.NewFlatObject(
			fmt.Sprintf("obj-%05d", i),
			map[string]string{"app": fmt.Sprintf("app-%d", i%100), "tier": []string{"front", "back", "stable"}[i%3]},
			nil,
		)
	}
	selector := selectorindex.MustParseSelector("app=app-42,tier in (front,back),!deprecated", "")

	b.ReportAllocs()
	b.ResetTimer()
	for i := 0; i < b.N; i++ {
		matched := 0
		for _, object := range objects {
			if selector.Matches(object.Labels, nil) {
				matched++
			}
		}
		if matched == 0 {
			b.Fatal("expected matches")
		}
	}
}
