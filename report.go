package rca

import (
	"fmt"
	"strings"
)

// String renders a deterministic human-readable attribution report.
func (r *Result) String() string {
	var b strings.Builder
	fmt.Fprintf(&b, "RCA report generated at %s | nodes=%d anomalous=%d edges=%d causal=%d filtered=%d SCCs=%d\n",
		r.GeneratedAt.Format("2006-01-02 15:04:05 MST"),
		r.Stats.NodeCount, r.Stats.AnomalousCount, r.Stats.EdgeCount,
		r.Stats.CausalEdgeCount, r.Stats.FilteredEdgeCount, r.Stats.SCCCount)

	if len(r.FilteredEdges) > 0 {
		b.WriteString("\nTemporal causal filter removed:\n")
		for _, fe := range r.FilteredEdges {
			fmt.Fprintf(&b, "  - %s -> %s [%s]\n", fe.Caller, fe.Callee, fe.ReasonCode)
		}
	}

	if len(r.SCCs) > 0 {
		b.WriteString("\nStrongly connected components:\n")
		for _, s := range r.SCCs {
			flag := ""
			if s.Cyclic {
				flag = " (cyclic)"
			}
			fmt.Fprintf(&b, "  SCC#%d%s root=%s members=[%s] condensedWalk=%.4f\n",
				s.ID, flag, s.RootID, strings.Join(s.Members, ","), s.WalkScore)
		}
	}

	b.WriteString("\nTop root causes:\n")
	for _, rc := range r.Ranked {
		cycle := ""
		if rc.InCycle {
			cycle = " [SCC-cycle]"
		}
		pure := ""
		if rc.PurePropagation {
			pure = " [pure-propagation penalized]"
		}
		fmt.Fprintf(&b, "  #%d %s score=%.4f confidence=%.3f%s%s\n",
			rc.Rank, rc.NodeID, rc.Score, rc.Confidence, cycle, pure)
		for _, reason := range rc.Reasons {
			fmt.Fprintf(&b, "      - %s\n", reason)
		}
	}

	if len(r.Warnings) > 0 {
		b.WriteString("\nWarnings:\n")
		for _, w := range r.Warnings {
			fmt.Fprintf(&b, "  - %s\n", w)
		}
	}
	return b.String()
}
