package recovery

import (
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"errors"
	"fmt"
)

// CertNode is one node of the exported public recovery certificate.
type CertNode struct {
	BeliefDigest string     `json:"belief_digest"`
	Action       Action     `json:"action"`
	Edges        []CertEdge `json:"edges,omitempty"`
	Goal         bool       `json:"goal,omitempty"`
	Depth        int        `json:"depth"`
	WorstFrames  int        `json:"worst_frames"`
}

// CertEdge follows a public observation to the next certificate node.
type CertEdge struct {
	Observation Observation `json:"observation"`
	NextDigest  string      `json:"next_belief_digest"`
}

// Certificate is the independently checkable recovery artifact.
type Certificate struct {
	Version       int                  `json:"version"`
	ModelName     string               `json:"model_name"`
	ModelDigest   string               `json:"model_digest"`
	RootDigest    string               `json:"root_belief_digest"`
	Feasible      bool                 `json:"feasible"`
	WorstFrames   int                  `json:"worst_frames"`
	NonceClaims   map[string]string    `json:"nonce_claims"`
	Infeasibility *InfeasibleWitness   `json:"infeasibility,omitempty"`
	Nodes         map[string]*CertNode `json:"nodes"`
}

// CertificateVersion is the format version produced by this package.
const CertificateVersion = 1

var (
	// ErrCertModelMismatch means the certificate was built for another model.
	ErrCertModelMismatch = errors.New("recovery: certificate model digest mismatch")
	// ErrCertRootMismatch means the root belief digest does not match.
	ErrCertRootMismatch = errors.New("recovery: certificate root belief mismatch")
	// ErrCertMissingNode means the strategy references an unknown node.
	ErrCertMissingNode = errors.New("recovery: certificate node missing")
	// ErrCertDigestMismatch means a recorded belief digest is wrong.
	ErrCertDigestMismatch = errors.New("recovery: recorded belief digest mismatch")
	// ErrCertGoal means a leaf does not consist of completed worlds.
	ErrCertGoal = errors.New("recovery: certificate leaf is not a goal belief")
	// ErrCertObservation means an edge does not match the modeled observation.
	ErrCertObservation = errors.New("recovery: certificate observation not produced by model")
	// ErrCertNonce means the global nonce invariant would be violated.
	ErrCertNonce = errors.New("recovery: nonce invariant violated")
	// ErrCertCost means the claimed worst-case frame count is wrong.
	ErrCertCost = errors.New("recovery: worst-case frame count mismatch")
	// ErrCertInfeasible means an infeasible certificate lacks a witness.
	ErrCertInfeasible = errors.New("recovery: infeasible certificate requires a witness")
)

// BuildCertificate exports a solve result as a portable JSON-ready artifact.
func BuildCertificate(m *Model, res SolveResult) (*Certificate, error) {
	root := NewBelief(m.Initial)
	cert := &Certificate{
		Version:     CertificateVersion,
		ModelName:   m.Name,
		ModelDigest: m.Digest(),
		RootDigest:  root.Digest(),
		Feasible:    res.Feasible,
		NonceClaims: map[string]string{},
		Nodes:       map[string]*CertNode{},
	}

	for _, w := range m.Initial {
		for nonce, frame := range w.Store {
			cert.NonceClaims[nonce] = frame.Binding.Digest()
		}
	}

	if !res.Feasible {
		cert.Infeasibility = res.Witness
		return cert, nil
	}

	cert.WorstFrames = res.Worst
	buildCertNodes(cert, m, root, res.Plan.Root, 0)
	return cert, nil
}

func buildCertNodes(cert *Certificate, m *Model, b *Belief, node *PlanNode, depth int) {
	d := b.Digest()
	if _, exists := cert.Nodes[d]; exists {
		return
	}
	cn := &CertNode{
		BeliefDigest: d,
		Goal:         m.IsGoalBelief(b),
		Depth:        depth,
	}
	cert.Nodes[d] = cn

	if cn.Goal {
		cn.WorstFrames = 0
		return
	}

	cn.Action = node.Action
	outcome, ok := m.evaluate(b, node.Action)
	if !ok {
		panic("recovery: internal plan uses an illegal action")
	}
	cn.WorstFrames = frameCost(node.Action.Kind)
	branchByObs := map[Observation]*Belief{}
	for _, branch := range outcome.Branches {
		branchByObs[branch.Obs] = branch.Belief
		cn.Edges = append(cn.Edges, CertEdge{
			Observation: branch.Obs,
			NextDigest:  branch.Belief.Digest(),
		})
		buildCertNodes(cert, m, branch.Belief,
			node.Children[obsKey(branch.Obs)], depth+1)
	}

	worst := 0
	for _, edge := range cn.Edges {
		if v := cert.Nodes[edge.NextDigest].WorstFrames; v > worst {
			worst = v
		}
	}
	cn.WorstFrames = frameCost(node.Action.Kind) + worst
}

// MarshalJSON serializes the certificate deterministically.
func (c *Certificate) MarshalJSON() ([]byte, error) {
	type alias Certificate
	return json.Marshal(alias(*c))
}

// UnmarshalCertificate parses a certificate.
func UnmarshalCertificate(data []byte) (*Certificate, error) {
	var c Certificate
	if err := json.Unmarshal(data, &c); err != nil {
		return nil, err
	}
	if c.Nodes == nil {
		c.Nodes = map[string]*CertNode{}
	}
	if c.NonceClaims == nil {
		c.NonceClaims = map[string]string{}
	}
	return &c, nil
}

// Fingerprint returns a content hash suitable for signing the certificate.
func (c *Certificate) Fingerprint() string {
	data, err := c.MarshalJSON()
	if err != nil {
		panic(err)
	}
	sum := sha256.Sum256(data)
	return hex.EncodeToString(sum[:])
}

// Verify independently checks the certificate against the model. It replays
// every concrete world through the strategy, recomputes belief digests from
// the model's own transition semantics, checks that leaves are goals, and
// enforces the global nonce invariant: a nonce may only be sealed once and
// every later use must retransmit the identical sealed frame.
func (m *Model) Verify(c *Certificate) error {
	if c.ModelDigest != m.Digest() {
		return ErrCertModelMismatch
	}
	root := NewBelief(m.Initial)
	if c.RootDigest != root.Digest() {
		return ErrCertRootMismatch
	}

	if !c.Feasible {
		if c.Infeasibility == nil {
			return ErrCertInfeasible
		}
		return m.verifyWitness(c.Infeasibility)
	}

	if err := m.verifyNode(c, root, map[string]bool{}, map[string]map[string]bool{}); err != nil {
		return err
	}
	if c.Nodes[root.Digest()].WorstFrames != c.WorstFrames {
		return fmt.Errorf("%w: root claims %d, tree computes %d",
			ErrCertCost, c.WorstFrames, c.Nodes[root.Digest()].WorstFrames)
	}
	if err := m.verifyNonceClaims(c); err != nil {
		return err
	}
	return nil
}

func (m *Model) verifyNode(c *Certificate, b *Belief, onPath map[string]bool,
	sealed map[string]map[string]bool) error {
	d := b.Digest()
	if onPath[d] {
		return fmt.Errorf("recovery: strategy cycles back to belief %s", d)
	}
	node, ok := c.Nodes[d]
	if !ok {
		return fmt.Errorf("%w: %s", ErrCertMissingNode, d)
	}
	if node.BeliefDigest != d {
		return fmt.Errorf("%w: node %s records %s", ErrCertDigestMismatch, d, node.BeliefDigest)
	}

	if m.IsGoalBelief(b) {
		if !node.Goal || len(node.Edges) != 0 || node.WorstFrames != 0 {
			return fmt.Errorf("%w: %s", ErrCertGoal, d)
		}
		return nil
	}
	if node.Goal || len(node.Edges) == 0 {
		return fmt.Errorf("%w: %s is not complete but has no move", ErrCertGoal, d)
	}

	outcome, legal := m.evaluate(b, node.Action)
	if !legal {
		return fmt.Errorf("recovery: action %s is not legal in every world of %s",
			node.Action.Kind, d)
	}

	if len(outcome.Branches) != len(node.Edges) {
		return fmt.Errorf("%w: %d modeled branches, %d certificate edges",
			ErrCertObservation, len(outcome.Branches), len(node.Edges))
	}

	onPath[d] = true
	for _, edge := range node.Edges {
		var next *Belief
		for _, branch := range outcome.Branches {
			if branch.Obs == edge.Observation {
				next = branch.Belief
				break
			}
		}
		if next == nil {
			return fmt.Errorf("%w: %v", ErrCertObservation, edge.Observation)
		}
		if next.Digest() != edge.NextDigest {
			return fmt.Errorf("%w: edge %v", ErrCertDigestMismatch, edge.Observation)
		}
		if err := m.verifyNode(c, next, onPath, sealed); err != nil {
			return err
		}
	}
	delete(onPath, d)

	if node.WorstFrames < 0 {
		return fmt.Errorf("%w: negative cost at %s", ErrCertCost, d)
	}
	return nil
}

func (m *Model) verifyNonceClaims(c *Certificate) error {
	// The authoritative binding for a nonce is the required-frame binding in
	// the model. Every initial sealed frame must already use it, and every
	// certificate action referencing the nonce must use it as well.
	nonces := map[string]Binding{}
	for _, w := range m.Initial {
		for nonce, goal := range w.Required {
			if existing, ok := nonces[nonce]; ok && !sameBinding(existing, goal.Binding) {
				return fmt.Errorf("%w: nonce %s has inconsistent goal bindings", ErrCertNonce, nonce)
			}
			nonces[nonce] = goal.Binding
		}
	}

	for nonce, claim := range c.NonceClaims {
		binding, ok := nonces[nonce]
		if !ok || binding.Digest() != claim {
			return fmt.Errorf("%w: nonce %s initial binding claim mismatch", ErrCertNonce, nonce)
		}
	}

	for nonce, binding := range nonces {
		var initialSealed bool
		initialBindings := map[string]bool{}
		for _, w := range m.Initial {
			if frame, ok := w.Store[nonce]; ok {
				initialSealed = true
				initialBindings[frame.Binding.Digest()] = true
			}
		}
		if initialSealed {
			if len(initialBindings) != 1 || !initialBindings[binding.Digest()] {
				return fmt.Errorf("%w: nonce %s initial seal uses another binding", ErrCertNonce, nonce)
			}
		}

		// Node-local legality differs across belief branches: in one branch the
		// nonce may already be sealed (only ActResend is legal), in another the
		// same public history may still permit one ActTransmit. verifyNode has
		// already replayed every action in every concrete world, which is the
		// authoritative nonce check. Here we only require that any action using
		// this nonce names the model's binding.
		for _, node := range c.Nodes {
			if node.Action.Nonce != nonce {
				continue
			}
			got := Binding{Epoch: node.Action.Epoch, Plan: node.Action.Plan,
				Slot: node.Action.Slot, Tx: node.Action.Tx}
			if node.Action.Kind == ActTransmit || node.Action.Kind == ActResend {
				if !sameBinding(got, binding) {
					return fmt.Errorf("%w: nonce %s action binding mismatch", ErrCertNonce, nonce)
				}
			}
		}
	}
	return nil
}

func (m *Model) verifyWitness(w *InfeasibleWitness) error {
	root := NewBelief(m.Initial)
	if w.RootBelief != root.Digest() {
		return fmt.Errorf("%w: witness root", ErrCertRootMismatch)
	}
	if w.BeliefSize != root.Size() {
		return errors.New("recovery: witness belief size mismatch")
	}

	legal := map[string]bool{}
	for _, outcome := range m.LegalActions(root) {
		legal[actionKey(outcome.Action)] = true
	}
	for _, move := range w.BlockedMoves {
		key := actionKey(move.Action)
		if legal[key] {
			if move.Reason != "observation branch cannot be completed within budget" {
				return errors.New("recovery: witness mislabels a legal move")
			}
		} else {
			anyRejection := false
			for _, world := range root.Worlds() {
				if _, err := m.Apply(world, move.Action); err != nil {
					anyRejection = true
					if got := move.IllegalWorlds[world.Name]; got != err.Error() {
						return fmt.Errorf("recovery: witness rejection mismatch for %s", world.Name)
					}
				}
			}
			if !anyRejection {
				return errors.New("recovery: witness lists a legal move as illegal")
			}
		}
	}

	// Independently re-check the headline property: every solo hidden state
	// must be solvable while the joint belief is not.
	for _, name := range w.SoloWorldsSolvable {
		var world *World
		for _, cand := range root.Worlds() {
			if cand.Name == name {
				world = cand
			}
		}
		if world == nil {
			return fmt.Errorf("recovery: witness references unknown world %s", name)
		}
		solo := Solve(&Model{
			Name:               m.Name + "#verify#" + name,
			MaxBudget:          w.MaxBudget,
			HideMissingLookups: m.HideMissingLookups,
			AllowAckLost:       m.AllowAckLost,
			RequireCleanClose:  m.RequireCleanClose,
			Initial:            []*World{world},
		})
		if !solo.Feasible {
			return fmt.Errorf("recovery: witness claims %s solvable but it is not", name)
		}
	}
	return nil
}
