package resource

import (
	"fmt"
	"math/big"
	"strings"
)

// LimitType identifies the entity a LimitRange item applies to.
type LimitType string

const (
	LimitTypeContainer             LimitType = "Container"
	LimitTypeInitContainer         LimitType = "InitContainer"
	LimitTypePod                   LimitType = "Pod"
	LimitTypePersistentVolumeClaim LimitType = "PersistentVolumeClaim"
)

// LimitRangeItem mirrors v1.LimitRangeItem.
type LimitRangeItem struct {
	Type                 LimitType
	Max                  ResourceList
	Min                  ResourceList
	Default              ResourceList
	DefaultRequest       ResourceList
	MaxLimitRequestRatio ResourceList
}

// LimitRange mirrors v1.LimitRange. Multiple ranges are applied in slice
// order; a later range only fills values still missing after earlier ranges.
type LimitRange struct {
	Name  string
	Items []LimitRangeItem
}

// Violation describes a single failed LimitRange constraint.
type Violation struct {
	RangeName string
	Type      LimitType
	Container string
	Resource  ResourceName
	Reason    string
}

// ViolationError aggregates all violations discovered in one admission pass.
type ViolationError struct {
	Violations []Violation
}

func (e *ViolationError) Error() string {
	if e == nil || len(e.Violations) == 0 {
		return "resource: limit range violations"
	}
	parts := make([]string, 0, len(e.Violations))
	for _, v := range e.Violations {
		parts = append(parts, fmt.Sprintf(
			"limitrange %q %s/%s %s: %s",
			v.RangeName, v.Type, v.Container, v.Resource, v.Reason))
	}
	return "resource: limit range violated: " + strings.Join(parts, "; ")
}

// ApplyLimitRanges injects defaults from every applicable LimitRange into the
// pod's containers (including init containers) and then validates the fully
// defaulted pod. The pod is mutated in place.
//
// Defaulting follows the Kubernetes rules applied in range order:
//
//  1. If neither request nor limit is present, both default values apply.
//  2. If only a limit is present, the default request is skipped and the
//     explicit limit is later copied back as the request.
//  3. If only a request is present, the default limit is still injected.
//  4. After every range is applied, any resource with a limit but no request
//     derives its request from that explicit limit.
func ApplyLimitRanges(pod *Pod, ranges []LimitRange) error {
	if pod == nil {
		return fmt.Errorf("resource: cannot apply limit ranges to nil pod")
	}
	for i := range pod.Spec.InitContainers {
		applyContainerDefaults(&pod.Spec.InitContainers[i], true, ranges)
	}
	for i := range pod.Spec.Containers {
		applyContainerDefaults(&pod.Spec.Containers[i], false, ranges)
	}
	if violations := ValidateLimitRanges(pod, ranges); len(violations) > 0 {
		return &ViolationError{Violations: violations}
	}
	return nil
}

func applyContainerDefaults(c *Container, isInit bool, ranges []LimitRange) {
	if c.Resources.Limits == nil {
		c.Resources.Limits = ResourceList{}
	}
	if c.Resources.Requests == nil {
		c.Resources.Requests = ResourceList{}
	}
	for _, lr := range ranges {
		for _, item := range lr.Items {
			if !itemApplies(item.Type, isInit) {
				continue
			}
			applyItemDefaults(c, item)
		}
	}
	// Explicit limit derives the default request when no request was given.
	for name, limit := range c.Resources.Limits {
		if !c.Resources.Requests.Has(name) {
			c.Resources.Requests[name] = Quantity{value: new(big.Rat).Set(limit.rat())}
		}
	}
}

func itemApplies(t LimitType, isInit bool) bool {
	switch t {
	case LimitTypeContainer:
		return true
	case LimitTypeInitContainer:
		return isInit
	default:
		return false
	}
}

func applyItemDefaults(c *Container, item LimitRangeItem) {
	// defaultRequest fills missing requests first; it never overwrites an
	// explicit request or one derived earlier in the same admission pass.
	for name, defaultRequest := range item.DefaultRequest {
		if !c.Resources.Requests.Has(name) {
			c.Resources.Requests[name] = Quantity{value: new(big.Rat).Set(defaultRequest.rat())}
		}
	}
	for name, defaultValue := range item.Default {
		hadLimit := c.Resources.Limits.Has(name)
		hadRequest := c.Resources.Requests.Has(name)
		switch {
		case !hadLimit && !hadRequest:
			// Neither supplied: both become the default value.
			c.Resources.Limits[name] = copyQuantity(defaultValue)
			c.Resources.Requests[name] = copyQuantity(defaultValue)
		case hadLimit && !hadRequest:
			// Explicit limit without request: derive request from that limit
			// (defaultRequest was already given its chance above and lost).
			c.Resources.Requests[name] = copyQuantity(c.Resources.Limits[name])
		case !hadLimit && hadRequest:
			// Explicit request without limit: keep the request, add default
			// limit.
			c.Resources.Limits[name] = copyQuantity(defaultValue)
		}
	}
}

func copyQuantity(q Quantity) Quantity {
	return Quantity{value: new(big.Rat).Set(q.rat())}
}

// ValidateLimitRanges checks Min/Max bounds and MaxLimitRequestRatio for every
// container item and the pod-level items. It never mutates the pod.
func ValidateLimitRanges(pod *Pod, ranges []LimitRange) []Violation {
	if pod == nil {
		return []Violation{{Reason: "nil pod"}}
	}
	var violations []Violation
	for i := range pod.Spec.InitContainers {
		violations = append(violations, validateContainer(pod.Spec.InitContainers[i], true, ranges)...)
	}
	for i := range pod.Spec.Containers {
		violations = append(violations, validateContainer(pod.Spec.Containers[i], false, ranges)...)
	}
	violations = append(violations, validatePodBounds(pod, ranges)...)
	return violations
}

func validateContainer(c Container, isInit bool, ranges []LimitRange) []Violation {
	var violations []Violation
	for _, lr := range ranges {
		for _, item := range lr.Items {
			if !itemApplies(item.Type, isInit) {
				continue
			}
			violations = append(violations, validateBounds(lr.Name, item.Type, c.Name, c.Resources, item)...)
			violations = append(violations, validateRatio(lr.Name, item.Type, c.Name, c.Resources, item.MaxLimitRequestRatio)...)
		}
	}
	return violations
}

func validateBounds(rangeName string, t LimitType, target string, res ResourceRequirements, item LimitRangeItem) []Violation {
	var violations []Violation
	for name, min := range item.Min {
		request, hasRequest := res.Requests[name]
		limit, hasLimit := res.Limits[name]
		if !hasRequest && !hasLimit {
			violations = append(violations, Violation{rangeName, t, target, name,
				fmt.Sprintf("must specify request/limit, minimum is %s", min.String())})
			continue
		}
		if hasRequest && request.Cmp(min) < 0 {
			violations = append(violations, Violation{rangeName, t, target, name,
				fmt.Sprintf("request %s is below minimum %s", request.String(), min.String())})
		}
		if hasLimit && limit.Cmp(min) < 0 {
			violations = append(violations, Violation{rangeName, t, target, name,
				fmt.Sprintf("limit %s is below minimum %s", limit.String(), min.String())})
		}
	}
	for name, max := range item.Max {
		if request, ok := res.Requests[name]; ok && request.Cmp(max) > 0 {
			violations = append(violations, Violation{rangeName, t, target, name,
				fmt.Sprintf("request %s exceeds maximum %s", request.String(), max.String())})
		}
		if limit, ok := res.Limits[name]; ok && limit.Cmp(max) > 0 {
			violations = append(violations, Violation{rangeName, t, target, name,
				fmt.Sprintf("limit %s exceeds maximum %s", limit.String(), max.String())})
		}
	}
	return violations
}

func validateRatio(rangeName string, t LimitType, target string, res ResourceRequirements, ratios ResourceList) []Violation {
	var violations []Violation
	for name, maxRatio := range ratios {
		request, hasRequest := res.Requests[name]
		limit, hasLimit := res.Limits[name]
		if !hasRequest || !hasLimit {
			violations = append(violations, Violation{rangeName, t, target, name,
				"maxLimitRequestRatio requires both request and limit"})
			continue
		}
		if request.IsZero() {
			violations = append(violations, Violation{rangeName, t, target, name,
				"maxLimitRequestRatio requires a non-zero request"})
			continue
		}
		actual := new(big.Rat).Quo(limit.Rat(), request.Rat())
		if actual.Cmp(maxRatio.Rat()) > 0 {
			violations = append(violations, Violation{rangeName, t, target, name,
				fmt.Sprintf("limit/request ratio %s exceeds maxLimitRequestRatio %s",
					actual.RatString(), maxRatio.String())})
		}
	}
	return violations
}

func validatePodBounds(pod *Pod, ranges []LimitRange) []Violation {
	aggregate := ResourceList{}
	for i := range pod.Spec.Containers {
		aggregate.Add(pod.Spec.Containers[i].Resources.Requests)
	}
	var violations []Violation
	for _, lr := range ranges {
		for _, item := range lr.Items {
			if item.Type != LimitTypePod {
				continue
			}
			res := ResourceRequirements{
				Requests: aggregate,
				Limits:   ResourceList{},
			}
			violations = append(violations, validateBounds(lr.Name, LimitTypePod, "", res, item)...)
		}
	}
	return violations
}
