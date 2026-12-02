package resource

import "testing"

func TestEffectivePodRequestsInitPeak(t *testing.T) {
	pod := &Pod{Spec: PodSpec{
		Containers: []Container{
			{Name: "a", Resources: ResourceRequirements{Requests: ResourceList{CPU: MustParse("1"), Memory: MustParse("1Gi")}}},
			{Name: "b", Resources: ResourceRequirements{Requests: ResourceList{CPU: MustParse("1"), Memory: MustParse("1Gi")}}},
		},
		InitContainers: []Container{
			{Name: "i1", Resources: ResourceRequirements{Requests: ResourceList{CPU: MustParse("500m"), Memory: MustParse("3Gi")}}},
		},
	}}
	req := EffectivePodRequests(pod)
	// Regular sum cpu=2 beats init peak 500m; init memory peak 3Gi beats sum 2Gi.
	if !req[CPU].Equal(MustParse("2")) {
		t.Errorf("effective cpu = %s, want 2", req[CPU])
	}
	if !req[Memory].Equal(MustParse("3Gi")) {
		t.Errorf("effective memory = %s, want 3Gi", req[Memory])
	}
}

func TestEffectivePodRequestsInitPeakWins(t *testing.T) {
	pod := &Pod{Spec: PodSpec{
		Containers: []Container{
			{Name: "a", Resources: ResourceRequirements{Requests: ResourceList{CPU: MustParse("500m")}}},
		},
		InitContainers: []Container{
			{Name: "i1", Resources: ResourceRequirements{Requests: ResourceList{CPU: MustParse("2")}}},
			{Name: "i2", Resources: ResourceRequirements{Requests: ResourceList{CPU: MustParse("3")}}},
		},
	}}
	req := EffectivePodRequests(pod)
	// Init containers run sequentially: only the single largest counts.
	if !req[CPU].Equal(MustParse("3")) {
		t.Fatalf("effective cpu = %s, want max init 3", req[CPU])
	}
}

func TestEffectivePodRequestsOverhead(t *testing.T) {
	pod := &Pod{Spec: PodSpec{
		Containers: []Container{
			{Name: "a", Resources: ResourceRequirements{Requests: ResourceList{CPU: MustParse("1")}}},
		},
		InitContainers: []Container{
			{Name: "i", Resources: ResourceRequirements{Requests: ResourceList{CPU: MustParse("2")}}},
		},
		Overhead: PodOverhead{CPU: MustParse("250m")},
	}}
	req := EffectivePodRequests(pod)
	// max(1, 2) + 0.25 = 2.25
	if !req[CPU].Equal(MustParse("2250m")) {
		t.Fatalf("effective cpu with overhead = %s, want 2.25", req[CPU])
	}
	lim := EffectivePodLimits(pod)
	if lim.Has(CPU) {
		t.Fatalf("no limits were defined, got %s", lim[CPU])
	}
}

func TestEffectivePodLimits(t *testing.T) {
	pod := &Pod{Spec: PodSpec{
		Containers: []Container{
			{Name: "a", Resources: ResourceRequirements{Limits: ResourceList{CPU: MustParse("1")}}},
			{Name: "b", Resources: ResourceRequirements{Limits: ResourceList{CPU: MustParse("1")}}},
		},
		InitContainers: []Container{
			{Name: "i", Resources: ResourceRequirements{Limits: ResourceList{CPU: MustParse("500m")}}},
		},
	}}
	lim := EffectivePodLimits(pod)
	if !lim[CPU].Equal(MustParse("2")) {
		t.Fatalf("effective limit = %s, want 2", lim[CPU])
	}
}

func TestBestEffortAndTerminating(t *testing.T) {
	be := &Pod{Spec: PodSpec{Containers: []Container{{Name: "a"}}}}
	if !IsBestEffort(be) {
		t.Fatal("container without resources is BestEffort")
	}
	notBE := cpuPod(ResourceList{CPU: MustParse("100m")}, nil, nil, nil)
	if IsBestEffort(notBE) {
		t.Fatal("container with requests is not BestEffort")
	}
	if IsTerminating(be) {
		t.Fatal("nil ActiveDeadlineSeconds is not terminating")
	}
	ads := int64(60)
	be.Spec.ActiveDeadlineSeconds = &ads
	if !IsTerminating(be) {
		t.Fatal("ActiveDeadlineSeconds set means terminating")
	}
}
