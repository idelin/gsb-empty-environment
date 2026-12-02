package rca

import (
	"fmt"
	"sort"
	"strings"
	"time"
)

// buildEvidence reconstructs a deterministic causal path from the latest
// alerted upstream node that can reach root through valid causal edges.
// BFS with a visited set makes path construction terminating on cycles.
func (a *analyzer) buildEvidence(rootID string, rc RootCause) EvidenceChain {
	chain := EvidenceChain{
		Path:        []string{rootID},
		Change:      rc.TopChange,
		ChangeDecay: rc.ChangeScore,
		Notes:       []string{},
	}

	reach := a.nodesReaching(rootID)
	start := a.chooseEvidenceStart(rootID, reach)
	if start == "" || start == rootID {
		chain.StartNode = rootID
		chain.Notes = append(chain.Notes, "未发现经时间因果过滤后的上游调用路径，根因由节点自身指标与变更先验支撑")
		a.fillTimeMarkers(&chain, []string{rootID})
		return chain
	}
	chain.StartNode = start

	path := a.bfsPath(start, rootID)
	if len(path) == 0 {
		chain.StartNode = rootID
		chain.Path = []string{rootID}
		chain.Notes = append(chain.Notes, "因果路径构造失败，仅保留根因节点")
		a.fillTimeMarkers(&chain, []string{rootID})
		return chain
	}
	chain.Path = path
	chain.Hops = len(path) - 1

	for i := 0; i+1 < len(path); i++ {
		from, to := path[i], path[i+1]
		ce, ok := a.hopEdge[[2]string{from, to}]
		if !ok {
			ce = causalEdge{Caller: from, Callee: to, Weight: 1, Traffic: 1, RetryFactor: 1, TimeCausal: true}
		}
		ev := EdgeEvidence{
			Caller:          from,
			Callee:          to,
			Traffic:         ce.Traffic,
			RetryFactor:     ce.RetryFactor,
			CausalWeight:    ce.Weight,
			DownstreamError: a.signals[to].ErrorComponent,
			TimeCausal:      ce.TimeCausal,
			IntraSCC:        a.sccOf[from] == a.sccOf[to],
		}
		chain.Edges = append(chain.Edges, ev)
		if ev.IntraSCC {
			chain.Notes = append(chain.Notes, fmt.Sprintf("边 %s->%s 位于同一强连通分量内，环依赖已通过 SCC 缩点与有界游走处理", from, to))
		}
	}
	a.fillTimeMarkers(&chain, path)

	return chain
}

func (a *analyzer) nodesReaching(root string) map[string]bool {
	reverse := make(map[string][]string)
	for u, edges := range a.causalAdj {
		for _, e := range edges {
			reverse[e.To] = append(reverse[e.To], u)
		}
	}
	seen := map[string]bool{root: true}
	queue := []string{root}
	for len(queue) > 0 {
		v := queue[0]
		queue = queue[1:]
		for _, u := range reverse[v] {
			if !seen[u] {
				seen[u] = true
				queue = append(queue, u)
			}
		}
	}
	return seen
}

// chooseEvidenceStart picks the latest-anomalous reachable upstream node;
// ties break by severity desc then node ID asc for determinism.
func (a *analyzer) chooseEvidenceStart(root string, reach map[string]bool) string {
	type candidate struct {
		id       string
		at       time.Time
		hasTime  bool
		severity float64
	}
	var cands []candidate
	for id := range reach {
		if id == root || !a.anomSet[id] {
			continue
		}
		n := a.nodeByID[id]
		cands = append(cands, candidate{id: id, at: n.AnomalyAt, hasTime: !n.AnomalyAt.IsZero(), severity: a.signals[id].Severity})
	}
	if len(cands) == 0 {
		return ""
	}
	sort.SliceStable(cands, func(i, j int) bool {
		if cands[i].hasTime != cands[j].hasTime {
			return cands[i].hasTime // timestamped candidates first
		}
		if cands[i].hasTime && !cands[i].at.Equal(cands[j].at) {
			return cands[i].at.After(cands[j].at) // later alert = further symptom upstream
		}
		if cands[i].severity != cands[j].severity {
			return cands[i].severity > cands[j].severity
		}
		return cands[i].id < cands[j].id
	})
	return cands[0].id
}

// bfsPath returns a shortest simple path from start to target over causal edges.
func (a *analyzer) bfsPath(start, target string) []string {
	if start == target {
		return []string{start}
	}
	parent := map[string]string{start: ""}
	queue := []string{start}
	for len(queue) > 0 {
		u := queue[0]
		queue = queue[1:]
		neighbors := append([]weightedEdge(nil), a.causalAdj[u]...)
		sort.SliceStable(neighbors, func(i, j int) bool { return neighbors[i].To < neighbors[j].To })
		for _, e := range neighbors {
			v := e.To
			if _, visited := parent[v]; visited {
				continue
			}
			parent[v] = u
			if v == target {
				path := []string{v}
				for cur := u; cur != ""; cur = parent[cur] {
					path = append(path, cur)
					if cur == start {
						break
					}
				}
				reverseStrings(path)
				return path
			}
			queue = append(queue, v)
		}
	}
	return nil
}

func reverseStrings(s []string) {
	for i, j := 0, len(s)-1; i < j; i, j = i+1, j-1 {
		s[i], s[j] = s[j], s[i]
	}
}

func (a *analyzer) fillTimeMarkers(chain *EvidenceChain, path []string) {
	for _, id := range path {
		at := a.nodeByID[id].AnomalyAt
		if at.IsZero() {
			continue
		}
		chain.TimeOrder = append(chain.TimeOrder, TimeMarker{NodeID: id, AnomalyAt: at})
	}
	sort.SliceStable(chain.TimeOrder, func(i, j int) bool {
		return chain.TimeOrder[i].AnomalyAt.Before(chain.TimeOrder[j].AnomalyAt)
	})
}

func changeKindCN(k ChangeKind) string {
	switch k {
	case ChangeRelease:
		return "发布"
	case ChangeConfig:
		return "配置变更"
	default:
		return string(k)
	}
}

// buildReasons renders the deterministic, human-readable evidence summary.
func buildReasons(cfg Config, rc RootCause, scc *SCC) []string {
	reasons := make([]string, 0, 6)
	reasons = append(reasons, fmt.Sprintf(
		"根因综合得分 %.3f（随机游走归一 %.3f、内在异常 %.3f、变更衰减先验 %.3f、时间因果 %.3f；传播惩罚系数 %.2f）",
		rc.Score, rc.WalkNorm, rc.IntrinsicScore, rc.ChangeScore, rc.TimeScore, rc.PenaltyFactor))

	sig := rc.Signals
	reasons = append(reasons, fmt.Sprintf(
		"节点指标：错误率 %.1f%%（异常分量 %.2f）、P99 延迟偏离 %.1f%%（分量 %.2f）、饱和度 %.2f（分量 %.2f）",
		sig.ErrorRate*100, sig.ErrorComponent,
		sig.P99Deviation*100, sig.LatencyComponent,
		sig.Saturation, sig.SaturationComponent))

	if rc.TopChange != nil {
		ev := rc.TopChange
		desc := ev.Description
		if desc == "" {
			desc = "-"
		}
		reasons = append(reasons, fmt.Sprintf(
			"变更时间窗先验：%s事件 %q 发生于 %s，衰减得分 %.3f（窗口 %s，半衰期 %s）",
			changeKindCN(ev.Kind), desc, ev.Time.Format("2006-01-02 15:04:05 MST"),
			rc.ChangeScore, cfg.ChangeWindow, cfg.ChangeHalfLife))
	}

	if scc != nil && scc.Cyclic {
		members := strings.Join(scc.Members, ", ")
		reasons = append(reasons, fmt.Sprintf(
			"循环依赖处理：节点位于 SCC#%d（%d 个成员：%s），Tarjan 缩点 + 有界重启游走保证环路不产生死循环",
			scc.ID, len(scc.Members), members))
	}

	switch {
	case rc.PurePropagation:
		reasons = append(reasons, fmt.Sprintf(
			"纯传播中间节点判定：%.0f%% 的错误分量可由跨 SCC 下游异常边解释，自身延迟/饱和度异常分量仅 %.2f，已施加惩罚（系数 %.2f）",
			rc.ExplainFraction*100, mathMax(rc.Signals.LatencyComponent, rc.Signals.SaturationComponent), rc.PenaltyFactor))
	case rc.ExplainFraction >= 0.5:
		reasons = append(reasons, fmt.Sprintf(
			"传播解释：%.0f%% 的错误分量来自下游异常边，且自身仍存在延迟/饱和度异常（最大分量 %.2f），仅作温和惩罚（系数 %.2f）",
			rc.ExplainFraction*100, mathMax(rc.Signals.LatencyComponent, rc.Signals.SaturationComponent), rc.PenaltyFactor))
	case rc.ExplainFraction > 0:
		reasons = append(reasons, fmt.Sprintf(
			"少量下游错误解释（%.0f%%），节点以自身异常证据为主", rc.ExplainFraction*100))
	}

	if len(rc.Evidence.Path) > 1 {
		reasons = append(reasons, fmt.Sprintf("因果证据链：%s（%d 跳，起点 %s）",
			strings.Join(rc.Evidence.Path, " -> "), rc.Evidence.Hops, rc.Evidence.StartNode))
	} else {
		reasons = append(reasons, "因果证据链：图中无其他节点经有效因果边可达该候选，归因以节点自身指标与变更证据为主")
	}

	return reasons
}

func mathMax(a, b float64) float64 {
	if a > b {
		return a
	}
	return b
}
