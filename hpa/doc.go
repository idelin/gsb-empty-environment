// Package hpa implements a self-contained, dependency-free model of the
// Kubernetes HorizontalPodAutoscaler (autoscaling/v2) replica decision
// pipeline.
//
// The package is deliberately split into small, composable pieces so that a
// control plane can reuse individual stages:
//
//   - Metric evaluation: Resource, Pods, Object and External metrics are each
//     converted into an independent desired replica count.
//   - Debouncing: the observed/target ratio is compared against a tolerance
//     band (1 +/- tolerance, 0.1 by default) and multi-metric results are
//     reduced with max.
//   - Stabilization: independent scale-up and scale-down recommendation
//     histories are kept. Inside a non-zero stabilization window, scale-down
//     uses the maximum historical recommendation and scale-up uses the
//     minimum historical recommendation.
//   - Rate limiting: the historical ledger of real scale events is replayed
//     against every (Pods|Percent, value, periodSeconds) policy. The policy
//     that permits the most (Max) or the least (Min) change wins, and the
//     result is clamped into [minReplicas, maxReplicas].
//
// # Metric formulas
//
// Let N be the number of pods that participate in the metric average, U the
// aggregate observed usage/value and T the target. Unless stated otherwise a
// metric recommendation is ceil(ratio * N) where ratio is the observed value
// divided by the target:
//
//	Resource + Utilization   ratio = (sum(usage)/sum(request)) / (target%/100)
//	Resource + AverageValue  ratio = (sum(usage)/N) / targetAverageValue
//	Pods     + AverageValue  ratio = (sum(value)/N) / targetAverageValue
//	Object/External + Value  ratio = value / targetValue
//	Object/External + Average ratio = (value/currentReplicas) / targetAverageValue
//
// For Object/External AverageValue the desired count reduces to
// ceil(value/targetAverageValue); for Value it is ceil(ratio*currentReplicas).
//
// On the scale-down branch the multiplier is the number of existing pods from
// the pod list (included + missing + young), with terminating/finished pods
// removed. Pods that are excluded from the metric calculation (for example, a
// pod that is still inside InitialReadinessDelay) therefore still count as
// existing replicas and guard against over-shrinking.
//
// # Conservative treatment of pods without usable metrics
//
// Pods that are terminating or finished are excluded completely. Pods that are
// missing a metric and still inside InitialReadinessDelay are excluded from the
// metric average, but they still count as existing replicas for scale-down
// safety. Pods that are unready, missing a metric, or whose CPU sample is still
// inside CPUInitializationPeriod are treated asymmetrically:
//
//   - when the usable pods recommend scaling up, the missing pods contribute
//     0% utilization (a missing pod never manufactures load);
//   - when the usable pods recommend scaling down, the missing pods contribute
//     100% utilization for Resource/Utilization metrics (the pod's full
//     request), and the target average for average-value metrics, so that a
//     lack of observations cannot cause a premature scale-down.
//
// The direction is decided from the usable (ready, observed, non-cold-start)
// pods only. A recommendation is never allowed to move against its own
// direction: an up recommendation is floored at the current replica count and
// a down recommendation is capped at the current replica count.
package hpa
