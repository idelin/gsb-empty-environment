package autoscaler

import (
	"fmt"
	"strings"
)

// PodRejection explains why a pending pod was excluded from scale-up analysis.
type PodRejection struct {
	Name      string
	Namespace string
	Reason    string
}

func (r PodRejection) String() string {
	if r.Namespace != "" {
		return r.Namespace + "/" + r.Name + ": " + r.Reason
	}
	return r.Name + ": " + r.Reason
}

// Rejection reasons.
const (
	RejectNotPending       = "not-pending"
	RejectDaemonSet        = "daemon-set-pod"
	RejectMirrorPod        = "mirror-or-static-pod"
	RejectUnfixableBlocker = "unschedulable-blocker-not-fixable-by-new-nodes"
	RejectNoNodeGroup      = "no-node-group-can-host-pod"
)

// FilterPendingPods keeps pending pods that a new node could plausibly help.
// Examples of rejected pods are DaemonSet replicas (which do not need
// capacity-based expansion), static/mirror pods, and pods blocked by a
// condition that adding a node cannot change (for example an already-bound
// PV conflict). Pods whose node selector, required affinity, volume zone, or
// tolerations cannot be satisfied by any supplied node template are also
// rejected.
func FilterPendingPods(pods []Pod, groups []NodeGroup) ([]Pod, []PodRejection) {
	accepted := make([]Pod, 0, len(pods))
	rejected := make([]PodRejection, 0)
	for _, p := range pods {
		if p.EffectivePhase() != PodPending {
			rejected = append(rejected, PodRejection{Name: p.Name, Namespace: p.Namespace, Reason: RejectNotPending})
			continue
		}
		if p.DaemonSetPod() {
			rejected = append(rejected, PodRejection{Name: p.Name, Namespace: p.Namespace, Reason: RejectDaemonSet})
			continue
		}
		if p.MirrorPodPod() {
			rejected = append(rejected, PodRejection{Name: p.Name, Namespace: p.Namespace, Reason: RejectMirrorPod})
			continue
		}
		if reason := unfixableSchedulingReason(p); reason != "" {
			rejected = append(rejected, PodRejection{Name: p.Name, Namespace: p.Namespace, Reason: reason})
			continue
		}
		if len(groups) > 0 && !anyGroupSupportsPod(groups, p) {
			rejected = append(rejected, PodRejection{Name: p.Name, Namespace: p.Namespace, Reason: RejectNoNodeGroup})
			continue
		}
		accepted = append(accepted, p)
	}
	return accepted, rejected
}

func allPodBlockers(p Pod) []string {
	out := append([]string(nil), p.UnschedulableReasons...)
	out = append(out, p.SchedulingBlockers...)
	return out
}

func unfixableSchedulingReason(p Pod) string {
	for _, blocker := range allPodBlockers(p) {
		reason := strings.ToLower(strings.TrimSpace(blocker))
		if reason == "" {
			continue
		}
		for _, phrase := range []string{
			"volume already bound",
			"persistentvolumeclaim is being used",
			"unbound immediate persistentvolumeclaims",
			"failed to attach volume",
			"failed to mount",
			"exceeded quota",
			"node(s) didn't have free ports",
			"network is unavailable",
			"pod is in the past",
			"invalid pod",
			"forbidden",
			"operation not permitted",
			"failed predicate",
			"didn't find available persistent volumes",
			"no available persistent volumes",
		} {
			if strings.Contains(reason, phrase) {
				return fmt.Sprintf("%s: %s", RejectUnfixableBlocker, blocker)
			}
		}
	}
	return ""
}

func anyGroupSupportsPod(groups []NodeGroup, p Pod) bool {
	for _, g := range groups {
		if templateSupportsPod(g, p) {
			return true
		}
	}
	return false
}

func groupTemplateLabels(g NodeGroup) map[string]string {
	return mergedLabels(g.Labels, g.Template.Labels)
}

func templateSupportsPod(g NodeGroup, p Pod) bool {
	labels := groupTemplateLabels(g)
	taints := mergedTaints(g.Template.Taints, g.Taints)
	zones := append([]string(nil), g.Zones...)
	if g.Template.Zone != "" {
		zones = []string{g.Template.Zone}
	}
	if len(zones) == 0 {
		zones = []string{""}
	}
	for _, zone := range zones {
		candidateLabels := mergedLabels(labels, nil)
		if zone != "" {
			candidateLabels["topology.kubernetes.io/zone"] = zone
			candidateLabels["failure-domain.beta.kubernetes.io/zone"] = zone
		}
		node := Node{Name: "template", Labels: candidateLabels, Taints: taints}
		ok, _ := podMatchesNodeBase(p, node, taints)
		if ok {
			return true
		}
	}
	return false
}
