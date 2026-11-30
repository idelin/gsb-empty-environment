package xdsclient

import (
	"fmt"
)

// validateBatch runs syntactic and reference-shape validation over one batch.
// It never inspects cross-store presence: an unresolvable reference is a
// warming condition, not a NACK condition, exactly like Envoy (a listener
// whose RDS route has not arrived yet must wait, not reject the update).
func validateBatch(t ResourceType, resources []*Resource, allowRepeatedNames bool) error {
	var errs []error
	seen := make(map[string]struct{}, len(resources))
	for i, r := range resources {
		if r == nil {
			errs = append(errs, fmt.Errorf("%s: resource at index %d is nil", t, i))
			continue
		}
		if r.Name == "" {
			errs = append(errs, fmt.Errorf("%s: resource at index %d has empty name", t, i))
			continue
		}
		if r.Type != "" && r.Type != t {
			errs = append(errs, fmt.Errorf("%s: resource %q carries mismatched type %q", t, r.Name, r.Type))
		}
		if !allowRepeatedNames {
			if _, dup := seen[r.Name]; dup {
				errs = append(errs, fmt.Errorf("%s: resource %q appears more than once in the batch", t, r.Name))
			}
			seen[r.Name] = struct{}{}
		}
		switch t {
		case LDS:
			if err := validateNameList(r.Name, "route_config", r.RouteConfigNames); err != nil {
				errs = append(errs, err)
			}
		case RDS:
			if err := validateNameList(r.Name, "cluster", r.ClusterNames); err != nil {
				errs = append(errs, err)
			}
		case CDS:
			// EDSClusterName may be empty: a static cluster has no EDS
			// dependency and activates immediately.
		case EDS:
			for i, ep := range r.Endpoints {
				if ep.Address == "" {
					errs = append(errs, fmt.Errorf("%s: resource %q endpoint %d has empty address", t, r.Name, i))
				}
				if ep.Port == 0 {
					errs = append(errs, fmt.Errorf("%s: resource %q endpoint %d has zero port", t, r.Name, i))
				}
			}
		}
	}
	if len(errs) == 0 {
		return nil
	}
	return &BatchError{Errs: errs}
}

func validateNameList(resourceName, field string, names []string) error {
	for i, name := range names {
		if name == "" {
			return fmt.Errorf("resource %q: %s reference at index %d is empty", resourceName, field, i)
		}
	}
	return nil
}
