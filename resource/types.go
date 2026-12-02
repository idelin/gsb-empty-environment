package resource

import "math/big"

// ResourceName is the name of a compute or count resource, e.g. "cpu",
// "memory", "pods" or "requests.storage".
type ResourceName string

// Well-known resource names used by the package.
const (
	CPU              ResourceName = "cpu"
	Memory           ResourceName = "memory"
	EphemeralStorage ResourceName = "ephemeral-storage"
	Storage          ResourceName = "requests.storage"
	Pods             ResourceName = "pods"
	RequestsCPU      ResourceName = "requests.cpu"
	RequestsMemory   ResourceName = "requests.memory"
	RequestsStorage  ResourceName = "requests.storage"
	LimitsCPU        ResourceName = "limits.cpu"
	LimitsMemory     ResourceName = "limits.memory"
	LimitsStorage    ResourceName = "limits.storage"
)

// ResourceList maps a resource name to its exact quantity.
type ResourceList map[ResourceName]Quantity

// Clone returns a deep copy of the list.
func (l ResourceList) Clone() ResourceList {
	if l == nil {
		return ResourceList{}
	}
	out := make(ResourceList, len(l))
	for name, q := range l {
		out[name] = Quantity{value: new(big.Rat).Set(q.rat())}
	}
	return out
}

// Get returns the named quantity or zero when absent.
func (l ResourceList) Get(name ResourceName) Quantity {
	if q, ok := l[name]; ok {
		return q
	}
	return Zero()
}

// Has reports whether the list contains the named resource.
func (l ResourceList) Has(name ResourceName) bool {
	_, ok := l[name]
	return ok
}

// Add adds every entry of other into the receiver (mutating it).
func (l ResourceList) Add(other ResourceList) {
	for name, q := range other {
		if current, ok := l[name]; ok {
			l[name] = current.Add(q)
		} else {
			l[name] = Quantity{value: new(big.Rat).Set(q.rat())}
		}
	}
}

// MergeMax keeps, per resource, the larger value of the two lists
// (mutating the receiver).
func (l ResourceList) MergeMax(other ResourceList) {
	for name, q := range other {
		if current, ok := l[name]; ok {
			if q.Cmp(current) > 0 {
				l[name] = Quantity{value: new(big.Rat).Set(q.rat())}
			}
			continue
		}
		l[name] = Quantity{value: new(big.Rat).Set(q.rat())}
	}
}

// Equal reports exact value equality for every key of both lists.
func (l ResourceList) Equal(other ResourceList) bool {
	if len(l) != len(other) {
		return false
	}
	for name, q := range l {
		o, ok := other[name]
		if !ok || !q.Equal(o) {
			return false
		}
	}
	return true
}

// ResourceRequirements mirrors the subset of the Kubernetes
// ResourceRequirements API consumed by admission control.
type ResourceRequirements struct {
	Limits   ResourceList
	Requests ResourceList
}

// Container mirrors a v1 Container's resource-relevant fields.
type Container struct {
	Name      string
	Resources ResourceRequirements
}

// PodOverhead is the pod-level overhead billed on top of container usage.
type PodOverhead map[ResourceName]Quantity

// PodSpec mirrors the resource-relevant subset of v1.PodSpec.
type PodSpec struct {
	Containers            []Container
	InitContainers        []Container
	Overhead              PodOverhead
	ActiveDeadlineSeconds *int64
	PriorityClassName     string
}

// Pod is the minimal representation of a workload admitted by the controller.
type Pod struct {
	UID       string
	Namespace string
	Spec      PodSpec
}
