package resize_test

import (
	"context"
	"errors"
	"testing"

	"prescreen.local/ps-140c8dec65/resize"
)

const testMiB int64 = 1024 * 1024

var errInjected = errors.New("injected runtime failure")

func guarReq(cpuMilli, memMiB int64) resize.ResourceRequirements {
	r := resize.Resources{CPUMillis: cpuMilli, MemoryBytes: memMiB * testMiB}
	return resize.ResourceRequirements{Requests: r, Limits: r}
}

func burstReq(cpuMilli, memMiB int64) resize.ResourceRequirements {
	return resize.ResourceRequirements{
		Requests: resize.Resources{CPUMillis: cpuMilli, MemoryBytes: memMiB * testMiB},
	}
}

func makeContainer(name string, req resize.ResourceRequirements, policy resize.ResizePolicy) resize.ContainerSpec {
	return resize.ContainerSpec{
		Name:        name,
		ContainerID: name + "-cid",
		Image:       "example/" + name + ":v1",
		Resources:   req,
		Policy:      policy,
	}
}

func makePodSpec(key, podName string, containers ...resize.ContainerSpec) resize.PodSpec {
	return resize.PodSpec{
		PodUID:     key + "-uid",
		Namespace:  "default",
		Name:       podName,
		NodeName:   "node-a",
		Containers: containers,
	}
}

func newTestManager(memCapMiB int64, rt *resize.FakeRuntime) *resize.Manager {
	if rt == nil {
		rt = resize.NewFakeRuntime()
	}
	return resize.NewManager(resize.Config{
		NodeName: "node-a",
		Capacity: resize.Resources{CPUMillis: 100_000, MemoryBytes: memCapMiB * testMiB},
		Runtime:  rt,
	})
}

func registerPod(t *testing.T, m *resize.Manager, key string, spec resize.PodSpec) resize.PodSnapshot {
	t.Helper()
	snap, err := m.RegisterPod(resize.PodRegistration{Key: key, Spec: spec})
	if err != nil {
		t.Fatalf("RegisterPod(%s): %v", key, err)
	}
	return snap
}

func submitOK(t *testing.T, m *resize.Manager, req resize.ResizeRequest) *resize.ResizeResult {
	t.Helper()
	res, err := m.SubmitResize(context.Background(), req)
	if err != nil {
		t.Fatalf("SubmitResize(%s): unexpected error: %v", req.PodKey, err)
	}
	return res
}

func submitExpectError(t *testing.T, m *resize.Manager, req resize.ResizeRequest) (*resize.ResizeResult, error) {
	t.Helper()
	res, err := m.SubmitResize(context.Background(), req)
	if err == nil {
		t.Fatalf("SubmitResize(%s): expected error, got result %+v", req.PodKey, res)
	}
	return res, err
}

func findEvent(events []resize.Event, typ resize.EventType, podKey string) (resize.Event, bool) {
	for _, ev := range events {
		if ev.Type == typ && ev.PodKey == podKey {
			return ev, true
		}
	}
	return resize.Event{}, false
}
