package chaos

import (
	"fmt"
	"sort"
)

// evaluateGuardrails runs every hard blast-radius fence against the resolved
// target set and returns all violations (never short-circuits, so the audit
// record shows the complete fence verdict).
func evaluateGuardrails(targets []Target, inventorySize int, cfg GuardrailConfig) []GuardrailViolation {
	cfg = cfg.normalized()
	violations := make([]GuardrailViolation, 0)

	violations = append(violations, checkProtectedLabels(targets, cfg.ProtectedLabels)...)
	violations = append(violations, checkBlastRadius(targets, inventorySize, cfg.MaxBlastRadiusPercent)...)
	violations = append(violations, checkAZSpread(targets, cfg.MaxAZsPerService)...)

	return violations
}

func checkProtectedLabels(targets []Target, protected map[string][]string) []GuardrailViolation {
	if len(protected) == 0 {
		return nil
	}
	keys := make([]string, 0, len(protected))
	for key := range protected {
		keys = append(keys, key)
	}
	sort.Strings(keys)

	var violations []GuardrailViolation
	for _, target := range targets {
		for _, key := range keys {
			value, present := target.Labels[key]
			if !present {
				continue
			}
			blockedValues := protected[key]
			if len(blockedValues) == 0 {
				violations = append(violations, GuardrailViolation{
					Code:    CodeProtectedLabel,
					Message: fmt.Sprintf("target %s carries protected core label key %q", target.ID, key),
					Fields: map[string]string{
						"target":      target.ID,
						"label_key":   key,
						"label_value": value,
						"rule":        "key_presence",
					},
				})
				continue
			}
			for _, blocked := range blockedValues {
				if value == blocked {
					violations = append(violations, GuardrailViolation{
						Code:    CodeProtectedLabel,
						Message: fmt.Sprintf("target %s carries protected label %s=%q", target.ID, key, value),
						Fields: map[string]string{
							"target":      target.ID,
							"label_key":   key,
							"label_value": value,
							"blocked":     blocked,
							"rule":        "value_blocklist",
						},
					})
					break
				}
			}
		}
	}
	return violations
}

func checkBlastRadius(targets []Target, inventorySize int, maxPercent float64) []GuardrailViolation {
	if inventorySize <= 0 || maxPercent <= 0 {
		return nil
	}
	percent := 100 * float64(len(targets)) / float64(inventorySize)
	if percent <= maxPercent+1e-9 {
		return nil
	}
	return []GuardrailViolation{{
		Code: CodeBlastRadius,
		Message: fmt.Sprintf(
			"selected %d/%d instances (%.4f%%) exceeds maxBlastRadiusPercent %.2f",
			len(targets), inventorySize, percent, maxPercent,
		),
		Fields: map[string]string{
			"selected":  itoa(len(targets)),
			"inventory": itoa(inventorySize),
			"percent":   fmt.Sprintf("%.4f", percent),
			"max":       fmt.Sprintf("%.2f", maxPercent),
		},
	}}
}

func checkAZSpread(targets []Target, maxAZsPerService int) []GuardrailViolation {
	if maxAZsPerService <= 0 {
		maxAZsPerService = 1
	}
	azsByService := make(map[string]map[string]struct{})
	for _, target := range targets {
		if azsByService[target.Service] == nil {
			azsByService[target.Service] = make(map[string]struct{})
		}
		azsByService[target.Service][target.AZ] = struct{}{}
	}

	services := make([]string, 0, len(azsByService))
	for service := range azsByService {
		services = append(services, service)
	}
	sort.Strings(services)

	var violations []GuardrailViolation
	for _, service := range services {
		azSet := azsByService[service]
		if len(azSet) <= maxAZsPerService {
			continue
		}
		azs := make([]string, 0, len(azSet))
		for az := range azSet {
			azs = append(azs, az)
		}
		sort.Strings(azs)
		violations = append(violations, GuardrailViolation{
			Code: CodeAZSpread,
			Message: fmt.Sprintf(
				"service %q would be disrupted across %d availability zones %v; limit is %d",
				service, len(azs), azs, maxAZsPerService,
			),
			Fields: map[string]string{
				"service":  service,
				"az_count": itoa(len(azs)),
				"azs":      joinSorted(azs),
				"max_azs":  itoa(maxAZsPerService),
			},
		})
	}
	return violations
}

func validatePlan(plan Plan) error {
	if plan.ID == "" {
		return fmt.Errorf("%w: plan ID is required", ErrInvalidPlan)
	}
	if len(plan.Actions) == 0 {
		return fmt.Errorf("%w: plan %q must declare at least one action", ErrInvalidPlan, plan.ID)
	}
	for index, action := range plan.Actions {
		if _, ok := KnownActionTypes[action.Type]; !ok {
			return fmt.Errorf("%w: plan %q action index %d has unknown type %q", ErrInvalidPlan, plan.ID, index, action.Type)
		}
	}
	if plan.Duration <= 0 {
		return fmt.Errorf("%w: plan %q duration must be positive", ErrInvalidPlan, plan.ID)
	}
	for index, probe := range plan.Probes {
		if probe.Check == nil {
			return fmt.Errorf("%w: plan %q probe index %d (%q) has no Check function", ErrInvalidPlan, plan.ID, index, probe.Name)
		}
		if probe.FailureThreshold < 0 {
			return fmt.Errorf("%w: plan %q probe %q FailureThreshold must be non-negative", ErrInvalidPlan, plan.ID, probe.Name)
		}
	}
	return nil
}

func joinSorted(values []string) string {
	out := ""
	for i, value := range values {
		if i > 0 {
			out += ","
		}
		out += value
	}
	return out
}
