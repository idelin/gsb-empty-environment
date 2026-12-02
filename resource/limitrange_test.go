package resource

import (
	"errors"
	"testing"
)

func asViolation(err error) bool {
	var ve *ViolationError
	return errors.As(err, &ve)
}

func cpuPod(requests, limits ResourceList, initReq, initLim ResourceList) *Pod {
	pod := &Pod{
		UID:       "p1",
		Namespace: "ns",
		Spec: PodSpec{
			Containers: []Container{{
				Name:      "app",
				Resources: ResourceRequirements{Requests: requests, Limits: limits},
			}},
		},
	}
	if initReq != nil || initLim != nil {
		pod.Spec.InitContainers = []Container{{
			Name:      "init",
			Resources: ResourceRequirements{Requests: initReq, Limits: initLim},
		}}
	}
	return pod
}

func TestApplyLimitRangesFullDefaulting(t *testing.T) {
	pod := cpuPod(nil, nil, nil, nil)
	lrs := []LimitRange{{
		Name: "lr",
		Items: []LimitRangeItem{{
			Type:           LimitTypeContainer,
			Default:        ResourceList{CPU: MustParse("1"), Memory: MustParse("512Mi")},
			DefaultRequest: ResourceList{CPU: MustParse("200m"), Memory: MustParse("128Mi")},
		}},
	}}
	if err := ApplyLimitRanges(pod, lrs); err != nil {
		t.Fatalf("unexpected error: %v", err)
	}
	c := pod.Spec.Containers[0]
	if !c.Resources.Requests[CPU].Equal(MustParse("200m")) {
		t.Errorf("default cpu request = %s", c.Resources.Requests[CPU])
	}
	if !c.Resources.Limits[CPU].Equal(MustParse("1")) {
		t.Errorf("default cpu limit = %s", c.Resources.Limits[CPU])
	}
	if !c.Resources.Requests[Memory].Equal(MustParse("128Mi")) {
		t.Errorf("default memory request = %s", c.Resources.Requests[Memory])
	}
}

func TestExplicitLimitDerivesRequest(t *testing.T) {
	pod := cpuPod(nil, ResourceList{CPU: MustParse("2")}, nil, nil)
	lrs := []LimitRange{{
		Name: "lr",
		Items: []LimitRangeItem{{
			Type:    LimitTypeContainer,
			Default: ResourceList{CPU: MustParse("1")},
		}},
	}}
	if err := ApplyLimitRanges(pod, lrs); err != nil {
		t.Fatalf("unexpected error: %v", err)
	}
	c := pod.Spec.Containers[0]
	if !c.Resources.Limits[CPU].Equal(MustParse("2")) {
		t.Errorf("explicit limit must be preserved: %s", c.Resources.Limits[CPU])
	}
	if !c.Resources.Requests[CPU].Equal(MustParse("2")) {
		t.Errorf("request must be derived from explicit limit, got %s", c.Resources.Requests[CPU])
	}
}

func TestExplicitRequestKeepsDefaultLimit(t *testing.T) {
	pod := cpuPod(ResourceList{CPU: MustParse("300m")}, nil, nil, nil)
	lrs := []LimitRange{{
		Name: "lr",
		Items: []LimitRangeItem{{
			Type:    LimitTypeContainer,
			Default: ResourceList{CPU: MustParse("1")},
		}},
	}}
	if err := ApplyLimitRanges(pod, lrs); err != nil {
		t.Fatalf("unexpected error: %v", err)
	}
	c := pod.Spec.Containers[0]
	if !c.Resources.Requests[CPU].Equal(MustParse("300m")) {
		t.Errorf("explicit request changed: %s", c.Resources.Requests[CPU])
	}
	if !c.Resources.Limits[CPU].Equal(MustParse("1")) {
		t.Errorf("default limit missing: %s", c.Resources.Limits[CPU])
	}
}

func TestMultipleLimitRangesFillOrder(t *testing.T) {
	pod := cpuPod(nil, nil, nil, nil)
	lrs := []LimitRange{
		{Name: "first", Items: []LimitRangeItem{{
			Type:    LimitTypeContainer,
			Default: ResourceList{CPU: MustParse("500m")},
		}}},
		{Name: "second", Items: []LimitRangeItem{{
			Type:           LimitTypeContainer,
			Default:        ResourceList{CPU: MustParse("2"), Memory: MustParse("1Gi")},
			DefaultRequest: ResourceList{Memory: MustParse("256Mi")},
		}}},
	}
	if err := ApplyLimitRanges(pod, lrs); err != nil {
		t.Fatalf("unexpected error: %v", err)
	}
	c := pod.Spec.Containers[0]
	if !c.Resources.Limits[CPU].Equal(MustParse("500m")) {
		t.Errorf("earlier range must win cpu limit, got %s", c.Resources.Limits[CPU])
	}
	if !c.Resources.Limits[Memory].Equal(MustParse("1Gi")) {
		t.Errorf("later range fills memory limit, got %s", c.Resources.Limits[Memory])
	}
	if !c.Resources.Requests[Memory].Equal(MustParse("256Mi")) {
		t.Errorf("memory default request wrong: %s", c.Resources.Requests[Memory])
	}
}

func TestInitContainerDefaults(t *testing.T) {
	pod := cpuPod(nil, nil, ResourceList{}, ResourceList{})
	lrs := []LimitRange{{
		Name: "lr",
		Items: []LimitRangeItem{{
			Type:    LimitTypeInitContainer,
			Default: ResourceList{CPU: MustParse("3")},
		}},
	}}
	if err := ApplyLimitRanges(pod, lrs); err != nil {
		t.Fatalf("unexpected error: %v", err)
	}
	init := pod.Spec.InitContainers[0]
	if !init.Resources.Limits[CPU].Equal(MustParse("3")) ||
		!init.Resources.Requests[CPU].Equal(MustParse("3")) {
		t.Fatalf("init container defaulting failed: %+v", init.Resources)
	}
	app := pod.Spec.Containers[0]
	if app.Resources.Limits.Has(CPU) {
		t.Fatalf("InitContainer-only range must not affect app containers")
	}
}

func TestMinMaxViolations(t *testing.T) {
	lrs := []LimitRange{{
		Name: "lr",
		Items: []LimitRangeItem{{
			Type: LimitTypeContainer,
			Min:  ResourceList{CPU: MustParse("1")},
			Max:  ResourceList{CPU: MustParse("4")},
		}},
	}}
	below := cpuPod(ResourceList{CPU: MustParse("500m")}, ResourceList{CPU: MustParse("500m")}, nil, nil)
	err := ApplyLimitRanges(below, lrs)
	var ve *ViolationError
	if !errors.As(err, &ve) {
		t.Fatalf("expected ViolationError for min, got %v", err)
	}
	above := cpuPod(ResourceList{CPU: MustParse("5")}, ResourceList{CPU: MustParse("5")}, nil, nil)
	if err := ApplyLimitRanges(above, lrs); !asViolation(err) {
		t.Fatalf("expected ViolationError for max, got %v", err)
	}
	ok := cpuPod(ResourceList{CPU: MustParse("2")}, ResourceList{CPU: MustParse("2")}, nil, nil)
	if err := ApplyLimitRanges(ok, lrs); err != nil {
		t.Fatalf("in-range pod rejected: %v", err)
	}
}

func TestMaxLimitRequestRatio(t *testing.T) {
	lrs := []LimitRange{{
		Name: "lr",
		Items: []LimitRangeItem{{
			Type:                 LimitTypeContainer,
			MaxLimitRequestRatio: ResourceList{CPU: MustParse("4")},
		}},
	}}
	bad := cpuPod(ResourceList{CPU: MustParse("100m")}, ResourceList{CPU: MustParse("1")}, nil, nil)
	if err := ApplyLimitRanges(bad, lrs); !asViolation(err) {
		t.Fatalf("ratio 10 should be rejected, got %v", err)
	}
	good := cpuPod(ResourceList{CPU: MustParse("250m")}, ResourceList{CPU: MustParse("1")}, nil, nil)
	if err := ApplyLimitRanges(good, lrs); err != nil {
		t.Fatalf("ratio 4 should pass: %v", err)
	}
	// Exact millisecond arithmetic: 300m limit / 100m request = 3.
	exact := cpuPod(ResourceList{CPU: MustParse("100m")}, ResourceList{CPU: MustParse("300m")}, nil, nil)
	if err := ApplyLimitRanges(exact, lrs); err != nil {
		t.Fatalf("ratio 3 should pass: %v", err)
	}
}

func TestPodLevelMinMax(t *testing.T) {
	lrs := []LimitRange{{
		Name: "lr",
		Items: []LimitRangeItem{{
			Type: LimitTypePod,
			Max:  ResourceList{CPU: MustParse("2")},
		}},
	}}
	pod := cpuPod(
		ResourceList{CPU: MustParse("1500m")}, ResourceList{CPU: MustParse("1500m")},
		nil, nil)
	if err := ApplyLimitRanges(pod, lrs); err != nil {
		t.Fatalf("1.5 cpu within pod max of 2: %v", err)
	}
	pod = cpuPod(
		ResourceList{CPU: MustParse("3")}, ResourceList{CPU: MustParse("3")},
		nil, nil)
	if err := ApplyLimitRanges(pod, lrs); !asViolation(err) {
		t.Fatalf("pod over aggregate max should fail, got %v", err)
	}
}
