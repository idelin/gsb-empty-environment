package specdecode

import (
	"errors"
	"fmt"
	"math"
)

// VerifyInput bundles the draft tree and the model distributions required to
// verify it.
//
// All probability vectors use vocabulary ids as indices and must sum to one.
// RootTarget / RootDraft describe the position immediately after the existing
// prefix. For a non-root flattened node j, Targets[j] and Drafts[j] describe
// the next-token position after node j (i.e. the distributions used to verify
// its children). Drafts[j] may be nil when j is a leaf; every other entry is
// required.
type VerifyInput struct {
	Tree      *DraftTree
	PrefixLen int

	// RootTarget is p_target at the root-candidate position.
	RootTarget []float64
	// RootDraft is p_draft, the proposal distribution shared by every root
	// candidate (multi-branch residual correction requires one shared proposal
	// distribution per tree level).
	RootDraft []float64

	// Targets[j] is p_target for tokens following flattened node j.
	Targets [][]float64
	// Drafts[j] is p_draft for the children of flattened node j.
	Drafts [][]float64

	// Temperature selects the verification mode:
	//   - T == 0: greedy exact-match verification;
	//   - T > 0: stochastic rejection sampling with residual correction.
	Temperature float64

	// Rand is the uniform random source for stochastic mode. It is ignored in
	// greedy mode. Inject a seeded math/rand.Rand for deterministic replay.
	Rand RNG
}

// VerifyResult is the outcome of one tree verification round.
type VerifyResult struct {
	// AcceptedFlat are the flattened node indices on the accepted root-to-node
	// path, in traversal order.
	AcceptedFlat []int
	// AcceptedTokens are the tokens corresponding to AcceptedFlat.
	AcceptedTokens []int
	// AcceptedLen is the number of accepted draft tokens.
	AcceptedLen int
	// BonusToken is the target-model token appended after the accepted path.
	// Every round produces exactly one bonus token.
	BonusToken int
	// BonusFromResidual reports whether the bonus token was drawn from the
	// residual distribution after all siblings of a level were rejected. When
	// false, the bonus follows the ordinary target distribution after a fully
	// accepted leaf path.
	BonusFromResidual bool
	// NewPrefixLen is PrefixLen + AcceptedLen + 1 (the bonus token advances one
	// more position).
	NewPrefixLen int
}

// Verify runs a single tree verification round and returns the accepted path
// and bonus token. Stochastic mode implements the SpecInfer / Leviathan
// multi-branch rule; greedy mode (Temperature == 0) reproduces target-model
// greedy decoding exactly.
func Verify(in *VerifyInput) (*VerifyResult, error) {
	if in == nil {
		return nil, errors.New("specdecode: nil VerifyInput")
	}
	if in.Tree == nil {
		return nil, errors.New("specdecode: VerifyInput has nil Tree")
	}
	if in.PrefixLen < 0 {
		return nil, fmt.Errorf("specdecode: negative prefix length %d", in.PrefixLen)
	}
	if in.Temperature < 0 {
		return nil, fmt.Errorf("specdecode: negative temperature %v", in.Temperature)
	}
	if err := checkDistribution(in.RootTarget, 1e-6); err != nil {
		return nil, fmt.Errorf("specdecode: invalid RootTarget: %w", err)
	}
	if err := checkDistribution(in.RootDraft, 1e-6); err != nil {
		return nil, fmt.Errorf("specdecode: invalid RootDraft: %w", err)
	}
	vocab := len(in.RootTarget)
	if len(in.RootDraft) != vocab {
		return nil, fmt.Errorf("specdecode: RootDraft has vocab size %d, want %d", len(in.RootDraft), vocab)
	}

	k := in.Tree.Len()
	if len(in.Targets) != k {
		return nil, fmt.Errorf("specdecode: got %d Targets entries, want %d", len(in.Targets), k)
	}
	if len(in.Drafts) != k {
		return nil, fmt.Errorf("specdecode: got %d Drafts entries, want %d", len(in.Drafts), k)
	}
	for j := 0; j < k; j++ {
		if err := checkDistribution(in.Targets[j], 1e-6); err != nil {
			return nil, fmt.Errorf("specdecode: invalid Targets[%d]: %w", j, err)
		}
		if len(in.Targets[j]) != vocab {
			return nil, fmt.Errorf("specdecode: Targets[%d] has vocab size %d, want %d", j, len(in.Targets[j]), vocab)
		}
		if len(in.Tree.children[j]) > 0 {
			if err := checkDistribution(in.Drafts[j], 1e-6); err != nil {
				return nil, fmt.Errorf("specdecode: invalid Drafts[%d]: %w", j, err)
			}
			if len(in.Drafts[j]) != vocab {
				return nil, fmt.Errorf("specdecode: Drafts[%d] has vocab size %d, want %d", j, len(in.Drafts[j]), vocab)
			}
		}
		if tok := in.Tree.tokens[j]; tok < 0 || tok >= vocab {
			return nil, fmt.Errorf("specdecode: node %d proposes token %d outside vocab [0,%d)", j, tok, vocab)
		}
	}

	if in.Temperature == 0 {
		return verifyGreedy(in)
	}
	if in.Rand == nil {
		return nil, errors.New("specdecode: stochastic verification requires a non-nil Rand")
	}
	return verifyStochastic(in)
}

func verifyStochastic(in *VerifyInput) (*VerifyResult, error) {
	tree := in.Tree
	k := tree.Len()

	accepted := make([]int, 0, k)
	currentParent := -1
	depth := 0

	// Working residual masses for the current tree level. Every level starts
	// from the fresh target / draft proposal distributions for that position.
	residualTarget := append([]float64(nil), in.RootTarget...)
	residualDraft := append([]float64(nil), in.RootDraft...)
	levelTarget := in.RootTarget

	for {
		siblings := levelSiblings(tree, depth, currentParent)
		levelAccepted := false

		for _, node := range siblings {
			x := tree.tokens[node]

			// Leviathan acceptance rule min(1, p_target(x) / p_draft(x)),
			// evaluated on the current residual masses.
			acceptProb := 1.0
			if residualDraft[x] <= eps {
				// No proposal mass: acceptance probability is exactly zero.
				acceptProb = 0
			} else {
				acceptProb = residualTarget[x] / residualDraft[x]
				if acceptProb > 1 {
					acceptProb = 1
				}
				if acceptProb < 0 {
					acceptProb = 0
				}
			}

			if in.Rand.Float64() < acceptProb {
				accepted = append(accepted, node)
				currentParent = node
				levelAccepted = true
				break
			}

			// Rejection: remove the matched probability mass so that later
			// siblings are tested against the corrected residuals.
			matched := math.Min(residualTarget[x], residualDraft[x])
			residualTarget[x] -= matched
			residualDraft[x] -= matched
			if residualTarget[x] < 0 {
				residualTarget[x] = 0
			}
			if residualDraft[x] < 0 {
				residualDraft[x] = 0
			}
		}

		if !levelAccepted {
			// Every sibling of this level was rejected: draw the bonus token
			// conditionally from normalize(max(0, rt - rd)), where rt and rd are
			// the residual target / draft masses after every sibling rejection.
			bonusDist := residualBonusDistribution(residualTarget, residualDraft, levelTarget)
			bonus, err := SampleCategorical(bonusDist, in.Rand.Float64())
			if err != nil {
				return nil, err
			}
			return buildResult(tree, in.PrefixLen, accepted, bonus, true), nil
		}

		// A node of this level was accepted.
		if len(tree.children[currentParent]) == 0 {
			// Accepted all the way to a leaf: the bonus comes from the ordinary
			// target distribution at the leaf.
			leafTarget := in.Targets[currentParent]
			bonus, err := SampleCategorical(leafTarget, in.Rand.Float64())
			if err != nil {
				return nil, err
			}
			return buildResult(tree, in.PrefixLen, accepted, bonus, false), nil
		}

		depth++
		levelTarget = in.Targets[currentParent]
		residualTarget = append([]float64(nil), levelTarget...)
		residualDraft = append([]float64(nil), in.Drafts[currentParent]...)
	}
}

func verifyGreedy(in *VerifyInput) (*VerifyResult, error) {
	tree := in.Tree
	k := tree.Len()

	accepted := make([]int, 0, k)
	currentParent := -1
	depth := 0
	target := in.RootTarget

	for {
		siblings := levelSiblings(tree, depth, currentParent)
		greedy, err := ArgMax(target)
		if err != nil {
			return nil, err
		}

		levelAccepted := false
		for _, node := range siblings {
			if tree.tokens[node] == greedy {
				accepted = append(accepted, node)
				currentParent = node
				levelAccepted = true
				break
			}
		}

		if !levelAccepted {
			// No branch matches the target's greedy token: emit it directly and
			// terminate, which is exactly what standalone greedy decoding does.
			return buildResult(tree, in.PrefixLen, accepted, greedy, true), nil
		}

		if len(tree.children[currentParent]) == 0 {
			leafGreedy, err := ArgMax(in.Targets[currentParent])
			if err != nil {
				return nil, err
			}
			return buildResult(tree, in.PrefixLen, accepted, leafGreedy, false), nil
		}

		depth++
		target = in.Targets[currentParent]
	}
}

func levelSiblings(tree *DraftTree, depth, currentParent int) []int {
	if depth == 0 {
		// A validated tree has exactly one root, at flattened position 0.
		return []int{0}
	}
	return tree.children[currentParent]
}

// residualBonusDistribution returns the Leviathan / SpecInfer bonus
// distribution normalize(max(0, rt - rd)) over the residual target (rt) and
// residual draft (rd) masses remaining after the level's sibling rejections.
// Its total mass M = sum_y max(0, rt(y) - rd(y)) equals the probability that
// every sibling is rejected, so conditional sampling reproduces the exact
// target marginals. On numerical underflow it falls back to levelTarget.
func residualBonusDistribution(residualTarget, residualDraft, fallback []float64) []float64 {
	n := len(residualTarget)
	out := make([]float64, n)
	mass := 0.0
	for i := 0; i < n; i++ {
		d := residualTarget[i]
		if i < len(residualDraft) && residualDraft[i] > 0 {
			d -= residualDraft[i]
		}
		if d > 0 {
			out[i] = d
			mass += d
		}
	}
	if mass <= eps {
		fb := make([]float64, len(fallback))
		copy(fb, fallback)
		return fb
	}
	for i := range out {
		out[i] /= mass
	}
	return out
}

func buildResult(tree *DraftTree, prefixLen int, acceptedFlat []int, bonus int, fromResidual bool) *VerifyResult {
	tokens := make([]int, len(acceptedFlat))
	for i, node := range acceptedFlat {
		tokens[i] = tree.tokens[node]
	}
	return &VerifyResult{
		AcceptedFlat:      append([]int(nil), acceptedFlat...),
		AcceptedTokens:    tokens,
		AcceptedLen:       len(acceptedFlat),
		BonusToken:        bonus,
		BonusFromResidual: fromResidual,
		NewPrefixLen:      prefixLen + len(acceptedFlat) + 1,
	}
}
