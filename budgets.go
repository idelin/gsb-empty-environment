package descheduler

import "fmt"

type budgetState struct {
	spec        PodDisruptionBudget
	expected    int
	current     int
	desired     int
	allowed     int
	healthKnown bool
}

func (b *budgetState) matches(pod *podState) bool {
	if b.spec.Namespace != "" && b.spec.Namespace != pod.pod.Namespace {
		return false
	}
	return b.spec.Selector.Matches(pod.pod.Labels)
}

func (b *budgetState) permits(pod *podState) (bool, string) {
	if !b.matches(pod) || pod.pod.Unhealthy {
		return true, ""
	}
	if b.allowed <= 0 {
		name := b.spec.Name
		if name == "" {
			name = "<unnamed>"
		}
		return false, fmt.Sprintf("PDB %s has no disruptions remaining", name)
	}
	return true, ""
}

func (b *budgetState) consume(pod *podState) {
	if !b.matches(pod) || pod.pod.Unhealthy {
		return
	}
	if b.allowed > 0 {
		b.allowed--
	}
}

func buildBudgetStates(cluster Cluster, pods []*podState) []*budgetState {
	states := make([]*budgetState, 0, len(cluster.PodDisruptionBudgets))
	for _, budget := range cluster.PodDisruptionBudgets {
		state := &budgetState{spec: budget}

		var matching []*podState
		for _, pod := range pods {
			if budget.Namespace != "" && budget.Namespace != pod.pod.Namespace {
				continue
			}
			if budget.Selector.Matches(pod.pod.Labels) {
				matching = append(matching, pod)
			}
		}

		state.expected = budget.ExpectedPods
		if state.expected <= 0 {
			state.expected = len(matching)
		}

		healthy := 0
		for _, pod := range matching {
			if !pod.pod.Unhealthy {
				healthy++
			}
		}
		switch {
		case budget.CurrentHealthySet:
			state.current = budget.CurrentHealthy
			state.healthKnown = true
		case budget.CurrentHealthy > 0:
			state.current = budget.CurrentHealthy
			state.healthKnown = true
		case len(matching) > 0:
			state.current = healthy
			state.healthKnown = true
		case state.expected > 0:
			state.healthKnown = true
		}
		if state.current > state.expected {
			state.expected = state.current
		}

		desired := 0
		if budget.DesiredHealthy > 0 {
			desired = budget.DesiredHealthy
		}
		if budget.MinAvailableSet || budget.MinAvailable > 0 {
			desired = maxInt(desired, budget.MinAvailable)
		}
		if budget.MinAvailablePercent > 0 {
			desired = maxInt(desired, percentCeil(budget.MinAvailablePercent, state.expected))
		}
		if budget.MaxUnavailableSet || budget.MaxUnavailable > 0 {
			desired = maxInt(desired, state.expected-budget.MaxUnavailable)
		}
		if budget.MaxUnavailablePercent > 0 {
			desired = maxInt(desired, state.expected-percentCeil(budget.MaxUnavailablePercent, state.expected))
		}
		state.desired = desired

		allowed := state.current - state.desired
		if allowed < 0 {
			allowed = 0
		}
		if budget.DisruptionsAllowed != nil {
			allowed = *budget.DisruptionsAllowed
			if allowed < 0 {
				allowed = 0
			}
			if state.healthKnown {
				healthyHeadroom := state.current - state.desired
				if healthyHeadroom < 0 {
					healthyHeadroom = 0
				}
				if allowed > healthyHeadroom {
					allowed = healthyHeadroom
				}
			}
		}
		state.allowed = allowed
		states = append(states, state)
	}
	return states
}

func maxInt(a, b int) int {
	if a > b {
		return a
	}
	return b
}
