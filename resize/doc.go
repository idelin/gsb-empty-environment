// Package resize implements a node-local coordination state machine for
// In-Place Pod Vertical Scaling (Kubernetes 1.33+ PodResize semantics)
// using only the Go standard library.
//
// # Overview
//
// A Manager owns one node's capacity accounting and a map of registered
// running pods. Each SubmitResize call carries the desired Pod spec
// (Spec.Containers[].Resources plus ResizePolicy). The manager:
//
//   - rejects immutable field drift (pod identity and container image/set)
//     and any runtime QoS class change (Guaranteed/Burstable/BestEffort);
//   - admits the aggregate request delta against node allocatable minus the
//     committed Status.AllocatedResources sum; oversell is intercepted and the
//     request enters the priority-ordered Deferred queue;
//   - splits containers by ResizePolicy: NotRequired containers are hot-updated
//     through Runtime.ApplyResources, while RestartContainer containers are
//     executed as one coordinated restart batch;
//   - runs a currentMemoryUsage safety-margin precheck before every memory
//     limit decrease and compensates all applied actions on any failure so
//     the Spec/AllocatedResources/runtime views stay atomic;
//   - re-evaluates the Deferred queue in priority order whenever capacity is
//     released (pod removal, scale-down commit, or NotifyResourcesReleased),
//     automatically waking waiters that now fit.
//
// All public methods are goroutine-safe. The Runtime interface is the only
// integration point with real cgroup/container runtimes; NewFakeRuntime
// provides an in-memory, fault-injecting implementation for tests.
//
// Example (see example_test.go):
//
//	rt := resize.NewFakeRuntime()
//	mgr := resize.NewManager(resize.Config{
//	    NodeName: "node-a",
//	    Capacity: resize.MiB(1024),
//	    Runtime:  rt,
//	})
//	mgr.RegisterPod(resize.PodRegistration{Key: "pod-1", Spec: spec})
//	res, err := mgr.SubmitResize(ctx, resize.ResizeRequest{PodKey: "pod-1", Proposed: desired})
package resize
