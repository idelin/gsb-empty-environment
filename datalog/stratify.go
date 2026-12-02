package datalog

import "fmt"

type edge struct {
	from    string
	to      string
	negated bool
}

type tarjanState struct {
	index   int
	indices map[string]int
	low     map[string]int
	onStack map[string]bool
	stack   []string
	sccs    [][]string
	sccOf   map[string]int
	edges   map[string][]edge
}

// Compiled is a validated, stratified program ready for evaluation.
type Compiled struct {
	Rules     []Rule
	Preds     []string
	Arity     map[string]int
	SCCs      [][]string
	Strata    [][]int
	StratumOf map[string]int
	groups    []ruleGroup
}

type ruleGroup struct {
	scc   int
	rules []compiledRule
}

type compiledRule struct {
	rule      Rule
	predSet   map[string]bool
	recursive bool
}

// Compile checks safety, builds the predicate dependency graph, runs Tarjan's
// SCC decomposition and assigns every SCC its stratum.
func Compile(rules []Rule) (*Compiled, error) {
	if err := checkSafety(rules); err != nil {
		return nil, err
	}

	edges := make(map[string][]edge)
	arity := make(map[string]int)
	predSet := make(map[string]bool)

	register := func(a Atom) error {
		if n, ok := arity[a.Pred]; ok && n != len(a.Args) {
			return fmt.Errorf("predicate %s used with conflicting arities %d and %d",
				a.Pred, n, len(a.Args))
		}
		arity[a.Pred] = len(a.Args)
		predSet[a.Pred] = true
		return nil
	}

	for _, rule := range rules {
		if err := register(rule.Head); err != nil {
			return nil, err
		}
		for _, lit := range rule.Body {
			if err := register(lit.Atom); err != nil {
				return nil, err
			}
			edges[rule.Head.Pred] = append(edges[rule.Head.Pred],
				edge{from: rule.Head.Pred, to: lit.Pred, negated: lit.Negated})
		}
	}

	preds := make([]string, 0, len(predSet))
	for p := range predSet {
		preds = append(preds, p)
	}
	sortStrings(preds)

	st := &tarjanState{
		indices: make(map[string]int),
		low:     make(map[string]int),
		onStack: make(map[string]bool),
		sccOf:   make(map[string]int),
		edges:   edges,
	}
	for _, p := range preds {
		if _, done := st.indices[p]; !done {
			st.strongConnect(p)
		}
	}

	if err := st.checkNegativeCycles(); err != nil {
		return nil, err
	}

	level := st.stratumLevels()

	maxLevel := 0
	for _, l := range level {
		if l > maxLevel {
			maxLevel = l
		}
	}
	strata := make([][]int, maxLevel+1)
	for sccID := range st.sccs {
		strata[level[sccID]] = append(strata[level[sccID]], sccID)
	}
	for i := range strata {
		sortInts(strata[i])
	}

	stratumOf := make(map[string]int)
	for sccID, members := range st.sccs {
		for _, p := range members {
			stratumOf[p] = level[sccID]
		}
	}

	groups := make([]ruleGroup, 0)
	for s := range strata {
		for _, sccID := range strata[s] {
			group := ruleGroup{scc: sccID}
			members := make(map[string]bool)
			for _, p := range st.sccs[sccID] {
				members[p] = true
			}
			for _, rule := range rules {
				if !members[rule.Head.Pred] {
					continue
				}
				ps := make(map[string]bool)
				for _, lit := range rule.Body {
					ps[lit.Pred] = true
				}
				group.rules = append(group.rules, compiledRule{
					rule:      rule,
					predSet:   ps,
					recursive: len(ps) > 0 && intersects(ps, members),
				})
			}
			if len(group.rules) > 0 {
				groups = append(groups, group)
			}
		}
	}

	return &Compiled{
		Rules:     rules,
		Preds:     preds,
		Arity:     arity,
		SCCs:      st.sccs,
		Strata:    strata,
		StratumOf: stratumOf,
		groups:    groups,
	}, nil
}

func intersects(a, b map[string]bool) bool {
	for k := range a {
		if b[k] {
			return true
		}
	}
	return false
}

func sortInts(s []int) {
	for i := 1; i < len(s); i++ {
		for j := i; j > 0 && s[j-1] > s[j]; j-- {
			s[j-1], s[j] = s[j], s[j-1]
		}
	}
}

func (st *tarjanState) strongConnect(v string) {
	st.indices[v] = st.index
	st.low[v] = st.index
	st.index++
	st.stack = append(st.stack, v)
	st.onStack[v] = true

	for _, e := range st.edges[v] {
		if _, done := st.indices[e.to]; !done {
			st.strongConnect(e.to)
			if st.low[e.to] < st.low[v] {
				st.low[v] = st.low[e.to]
			}
		} else if st.onStack[e.to] {
			if st.indices[e.to] < st.low[v] {
				st.low[v] = st.indices[e.to]
			}
		}
	}

	if st.low[v] == st.indices[v] {
		sccID := len(st.sccs)
		var component []string
		for {
			w := st.stack[len(st.stack)-1]
			st.stack = st.stack[:len(st.stack)-1]
			st.onStack[w] = false
			st.sccOf[w] = sccID
			component = append(component, w)
			if w == v {
				break
			}
		}
		sortStrings(component)
		st.sccs = append(st.sccs, component)
	}
}

func (st *tarjanState) checkNegativeCycles() error {
	for _, members := range st.sccs {
		memberSet := make(map[string]bool, len(members))
		for _, p := range members {
			memberSet[p] = true
		}
		for _, p := range members {
			for _, e := range st.edges[p] {
				if e.negated && memberSet[e.to] {
					return fmt.Errorf("%w: SCC %v contains negative edge %s -> !%s",
						ErrNonStratifiable, members, e.from, e.to)
				}
			}
		}
	}
	return nil
}

// stratumLevels computes, for each SCC, one plus the maximum level of every
// predecessor SCC, forcing negated predecessors strictly below. This is a
// topological longest-path computation on the condensed DAG.
func (st *tarjanState) stratumLevels() []int {
	n := len(st.sccs)
	level := make([]int, n)

	var visit func(scc int) int
	visit = func(scc int) int {
		if level[scc] != 0 {
			return level[scc]
		}
		best := 0
		memberSet := make(map[string]bool)
		for _, p := range st.sccs[scc] {
			memberSet[p] = true
		}
		for _, p := range st.sccs[scc] {
			for _, e := range st.edges[p] {
				other := st.sccOf[e.to]
				if other == scc {
					continue
				}
				cand := visit(other)
				if e.negated || !memberSet[e.to] {
					cand++
				}
				if cand > best {
					best = cand
				}
			}
		}
		level[scc] = best
		return best
	}

	for scc := 0; scc < n; scc++ {
		visit(scc)
	}
	return level
}

// StratumCount reports the number of evaluation strata.
func (c *Compiled) StratumCount() int { return len(c.Strata) }
