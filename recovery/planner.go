package recovery

import "sort"

// PlanNode is one internal node of a public recovery strategy.
type PlanNode struct {
	Action   Action               `json:"action"`
	Children map[string]*PlanNode `json:"children"`
}

// Plan is a strong public strategy together with its frame-optimal cost.
type Plan struct {
	Root      *PlanNode `json:"root"`
	Worst     int       `json:"worst"`
	Reached   int       `json:"reached_beliefs"`
	MaxBudget int       `json:"max_budget"`
}

// BlockedMove records a first move that fails and why.
type BlockedMove struct {
	Action Action `json:"action"`
	Reason string `json:"reason"`
	// IllegalWorlds lists worlds in which the move itself is illegal, with
	// the error class that rejected it.
	IllegalWorlds map[string]string `json:"illegal_worlds,omitempty"`
}

// InfeasibleWitness explains why no common public first move can succeed.
type InfeasibleWitness struct {
	RootBelief         string        `json:"root_belief"`
	BeliefSize         int           `json:"belief_size"`
	BlockedMoves       []BlockedMove `json:"blocked_moves"`
	SoloWorldsSolvable []string      `json:"solo_worlds_solvable"`
	MaxBudget          int           `json:"max_budget"`
}

// SolveResult is returned for every model, feasible or not.
type SolveResult struct {
	Model    string             `json:"model"`
	Feasible bool               `json:"feasible"`
	Worst    int                `json:"worst,omitempty"`
	Plan     *Plan              `json:"plan,omitempty"`
	Witness  *InfeasibleWitness `json:"witness,omitempty"`
}

type solver struct {
	model   *Model
	budget  int
	memo    map[string]bool
	path    map[string]bool
	reached int
}

// Solve decides whether a public strategy exists that completes every
// compatible send history, and returns one minimizing the worst-case number
// of extra frames. When no strategy exists it returns an infeasibility
// witness rather than failing silently.
func Solve(m *Model) SolveResult {
	budget := m.MaxBudget
	if budget <= 0 {
		budget = 8
	}
	root := NewBelief(m.Initial)

	for b := 0; b <= budget; b++ {
		s := &solver{
			model:  m,
			budget: b,
			memo:   map[string]bool{},
			path:   map[string]bool{},
		}
		node, ok := s.solve(root, 0)
		if ok {
			worst := worstFrames(node)
			return SolveResult{
				Model:    m.Name,
				Feasible: true,
				Worst:    worst,
				Plan: &Plan{
					Root:      node,
					Worst:     worst,
					Reached:   s.reached,
					MaxBudget: budget,
				},
			}
		}
	}

	return SolveResult{
		Model:    m.Name,
		Feasible: false,
		Witness:  buildWitness(m, root, budget),
	}
}

func (s *solver) solve(b *Belief, spent int) (*PlanNode, bool) {
	if s.model.IsGoalBelief(b) {
		return &PlanNode{Children: map[string]*PlanNode{}}, true
	}
	d := b.Digest()
	if s.path[d] {
		// A strategy that needs to revisit a belief cannot be strongly solved:
		// the public history has returned to a prior information state, so
		// the same decision would recur forever.
		return nil, false
	}
	if memo, ok := s.memo[d]; ok && !memo {
		return nil, false
	}
	if spent > s.budget {
		return nil, false
	}

	s.path[d] = true
	s.reached++

	var lastFail error
	for _, outcome := range s.model.LegalActions(b) {
		if spent+outcome.Cost > s.budget {
			continue
		}
		node := &PlanNode{Action: outcome.Action, Children: map[string]*PlanNode{}}
		all := true
		for _, branch := range outcome.Branches {
			child, ok := s.solve(branch.Belief, spent+outcome.Cost)
			if !ok {
				all = false
				break
			}
			node.Children[obsKey(branch.Obs)] = child
		}
		if all {
			delete(s.path, d)
			s.memo[d] = true
			return node, true
		}
		lastFail = errExhausted
	}

	delete(s.path, d)
	if lastFail != nil || len(s.model.LegalActions(b)) == 0 {
		s.memo[d] = false
	}
	return nil, false
}

// IsGoalBelief exposes goal membership for the planner and the verifier.
func (m *Model) IsGoalBelief(b *Belief) bool { return b.Goal(m) }

var errExhausted = sentinelError("recovery: all public moves exhausted")

type sentinelError string

func (e sentinelError) Error() string { return string(e) }

func worstFrames(node *PlanNode) int {
	if node == nil || len(node.Children) == 0 {
		return 0
	}
	base := frameCost(node.Action.Kind)
	worst := 0
	for _, child := range node.Children {
		if v := worstFrames(child); v > worst {
			worst = v
		}
	}
	return base + worst
}

func buildWitness(m *Model, root *Belief, budget int) *InfeasibleWitness {
	w := &InfeasibleWitness{
		RootBelief: root.Digest(),
		BeliefSize: root.Size(),
		MaxBudget:  budget,
	}

	for _, outcome := range m.LegalActions(root) {
		blocked := BlockedMove{Action: outcome.Action}
		failed := false
		for _, branch := range outcome.Branches {
			if branch.Belief.Goal(m) {
				continue
			}
			blocked.Reason = "observation branch cannot be completed within budget"
			failed = true
			break
		}
		if failed {
			w.BlockedMoves = append(w.BlockedMoves, blocked)
		}
	}

	// Illegal first moves carry the concrete rejection per world, e.g. one
	// hidden state rejecting a fresh seal with ErrNonceReuse while the other
	// rejects the retransmit with ErrNoSealedFrame. Candidates are collected
	// from every world because stored-frame availability differs by history.
	seen := map[Action]bool{}
	var candidates []Action
	for _, world := range root.Worlds() {
		for _, a := range m.candidateActions(NewBelief([]*World{world})) {
			if !seen[a] {
				seen[a] = true
				candidates = append(candidates, a)
			}
		}
	}
	for _, a := range candidates {
		illegal := map[string]string{}
		for _, world := range root.Worlds() {
			if _, err := m.Apply(world, a); err != nil {
				illegal[world.Name] = err.Error()
			}
		}
		if len(illegal) == 0 {
			continue
		}
		w.BlockedMoves = append(w.BlockedMoves, BlockedMove{
			Action:        a,
			Reason:        "move is illegal in at least one compatible world",
			IllegalWorlds: illegal,
		})
	}

	for _, world := range root.Worlds() {
		solo := Solve(&Model{
			Name:               m.Name + "#solo#" + world.Name,
			MaxBudget:          budget,
			HideMissingLookups: m.HideMissingLookups,
			AllowAckLost:       m.AllowAckLost,
			RequireCleanClose:  m.RequireCleanClose,
			Initial:            []*World{world},
		})
		if solo.Feasible {
			w.SoloWorldsSolvable = append(w.SoloWorldsSolvable, world.Name)
		}
	}
	sort.Strings(w.SoloWorldsSolvable)
	return w
}

func obsKey(o Observation) string {
	return joinDigest(
		itoa(int(o.Kind)), string(o.Line), itoa(int(o.Slot)),
		itoa(o.Length), string(o.To), itoa(int(o.Result)),
		itoa(int(o.Found)), o.Nonce, o.Cipher,
	)
}
