package resource

// SumContainerRequests totals the requests of the regular (non-init)
// containers, resource by resource.
func SumContainerRequests(pod *Pod) ResourceList {
	out := ResourceList{}
	if pod == nil {
		return out
	}
	for i := range pod.Spec.Containers {
		out.Add(pod.Spec.Containers[i].Resources.Requests)
	}
	return out
}

// SumContainerLimits totals the limits of the regular containers.
func SumContainerLimits(pod *Pod) ResourceList {
	out := ResourceList{}
	if pod == nil {
		return out
	}
	for i := range pod.Spec.Containers {
		out.Add(pod.Spec.Containers[i].Resources.Limits)
	}
	return out
}

// MaxInitContainerRequests returns, per resource, the largest request observed
// on any single init container: the startup peak a scheduler/quota controller
// must account for.
func MaxInitContainerRequests(pod *Pod) ResourceList {
	out := ResourceList{}
	if pod == nil {
		return out
	}
	for i := range pod.Spec.InitContainers {
		out.MergeMax(pod.Spec.InitContainers[i].Resources.Requests)
	}
	return out
}

// MaxInitContainerLimits returns the per-resource maximum init container
// limit.
func MaxInitContainerLimits(pod *Pod) ResourceList {
	out := ResourceList{}
	if pod == nil {
		return out
	}
	for i := range pod.Spec.InitContainers {
		out.MergeMax(pod.Spec.InitContainers[i].Resources.Limits)
	}
	return out
}

// EffectivePodRequests implements the Kubernetes effective request formula:
//
//	max(sum(regular container requests), max(single init container request))
//	+ pod overhead
//
// Init containers run sequentially, so only the largest single one can ever
// overlap the regular container footprint.
func EffectivePodRequests(pod *Pod) ResourceList {
	effective := SumContainerRequests(pod)
	effective.MergeMax(MaxInitContainerRequests(pod))
	if pod != nil && len(pod.Spec.Overhead) > 0 {
		effective.Add(ResourceList(pod.Spec.Overhead))
	}
	return effective
}

// EffectivePodLimits applies the same max(regular sum, init peak) rule to
// limits; overhead is not added because the runtime does not bill an extra
// limit for overhead.
func EffectivePodLimits(pod *Pod) ResourceList {
	effective := SumContainerLimits(pod)
	effective.MergeMax(MaxInitContainerLimits(pod))
	return effective
}

// IsBestEffort reports whether the pod has no requests and no limits on any
// regular container, which is exactly the Kubernetes BestEffort QoS rule.
func IsBestEffort(pod *Pod) bool {
	if pod == nil {
		return false
	}
	for i := range pod.Spec.Containers {
		if len(pod.Spec.Containers[i].Resources.Requests) > 0 ||
			len(pod.Spec.Containers[i].Resources.Limits) > 0 {
			return false
		}
	}
	return true
}

// IsTerminating reports whether the pod is bound to an ActiveDeadlineSeconds,
// the predicate backing the Terminating / NotTerminating quota scopes.
func IsTerminating(pod *Pod) bool {
	return pod != nil && pod.Spec.ActiveDeadlineSeconds != nil
}
