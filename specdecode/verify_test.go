package specdecode

import (
	"math"
	"math/rand"
	"reflect"
	"testing"
)

// scriptedRNG returns queued uniform draws and fails on unexpected extra calls.
type scriptedRNG struct {
	draws []float64
	pos   int
	t     *testing.T
}

func (r *scriptedRNG) Float64() float64 {
	if r.pos >= len(r.draws) {
		r.t.Fatalf("scriptedRNG exhausted: unexpected Float64 call #%d", r.pos)
	}
	u := r.draws[r.pos]
	r.pos++
	return u
}

func uniformDist(n int) []float64 {
	d := make([]float64, n)
	for i := range d {
		d[i] = 1.0 / float64(n)
	}
	return d
}

// sampleWithoutReplacement draws n distinct vocabulary indices from q.
func sampleWithoutReplacement(q []float64, n int, rng *rand.Rand) []int {
	picked := make([]int, 0, n)
	used := make(map[int]bool)
	for len(picked) < n {
		x, err := SampleCategorical(q, rng.Float64())
		if err != nil {
			panic(err)
		}
		if !used[x] {
			used[x] = true
			picked = append(picked, x)
		}
	}
	return picked
}

// TestSingleCandidateLeviathanMarginal proves the root-level single-candidate
// round reproduces the target distribution exactly: candidates are sampled from
// q as a real draft model would do.
func TestSingleCandidateLeviathanMarginal(t *testing.T) {
	const trials = 150000
	p := []float64{0.08, 0.15, 0.22, 0.25, 0.30}
	q := []float64{0.30, 0.10, 0.20, 0.25, 0.15}
	// Independent streams: proposal generation must not share the verifier's
	// stream, since the number of internal draws depends on accept/reject.
	proposalRNG := rand.New(rand.NewSource(20261130))
	verifyRNG := rand.New(rand.NewSource(987654321))

	counts := make([]int, len(p))
	residualBonus := 0
	for n := 0; n < trials; n++ {
		root, err := SampleCategorical(q, proposalRNG.Float64())
		if err != nil {
			t.Fatal(err)
		}
		tree, err := NewDraftTree([]int{root}, []int{-1})
		if err != nil {
			t.Fatal(err)
		}
		res, err := Verify(&VerifyInput{
			Tree:        tree,
			RootTarget:  p,
			RootDraft:   q,
			Targets:     [][]float64{uniformDist(len(p))},
			Drafts:      [][]float64{nil},
			Temperature: 1,
			Rand:        verifyRNG,
		})
		if err != nil {
			t.Fatalf("Verify: %v", err)
		}
		out := res.BonusToken
		if res.AcceptedLen == 1 {
			out = res.AcceptedTokens[0]
		} else {
			residualBonus++
		}
		counts[out]++
	}

	assertDistributionMatch(t, counts, p, trials, 13.277, 0.012)

	// Theoretical single-candidate rejection probability M = sum max(0, q-p).
	m := 0.0
	for i := range p {
		if q[i] > p[i] {
			m += q[i] - p[i]
		}
	}
	got := float64(residualBonus) / float64(trials)
	if math.Abs(got-m) > 0.01 {
		t.Fatalf("residual bonus rate = %.4f, want theoretical %.4f", got, m)
	}
}

// TestStochasticMultiBranchUnbiased exercises level-1 sibling residual
// iteration with randomized 4-node trees and proves the first emitted token
// still follows the target distribution, while deeper acceptance paths occur.
func TestStochasticMultiBranchUnbiased(t *testing.T) {
	const trials = 150000
	p := []float64{0.08, 0.15, 0.22, 0.25, 0.30}
	q := []float64{0.30, 0.10, 0.20, 0.25, 0.15}
	// Distributions for positions after the first draft token.
	p1 := []float64{0.10, 0.10, 0.10, 0.35, 0.35}
	q1 := []float64{0.25, 0.25, 0.20, 0.15, 0.15}
	proposalRNG := rand.New(rand.NewSource(424242))
	verifyRNG := rand.New(rand.NewSource(31337))

	counts := make([]int, len(p))
	deepAccepts, residualBonuses := 0, 0
	for n := 0; n < trials; n++ {
		root, err := SampleCategorical(q, proposalRNG.Float64())
		if err != nil {
			t.Fatal(err)
		}
		// Two level-1 siblings drawn independently from q1.
		sib0, err := SampleCategorical(q1, proposalRNG.Float64())
		if err != nil {
			t.Fatal(err)
		}
		sib1, err := SampleCategorical(q1, proposalRNG.Float64())
		if err != nil {
			t.Fatal(err)
		}
		siblings := []int{sib0, sib1}
		grand, err := SampleCategorical(q1, proposalRNG.Float64())
		if err != nil {
			t.Fatal(err)
		}
		// Tree: node0 root candidate, nodes 1-2 level-1 siblings, node3 child.
		tree, err := NewDraftTree(
			[]int{root, siblings[0], siblings[1], grand},
			[]int{-1, 0, 0, 1},
		)
		if err != nil {
			t.Fatal(err)
		}
		res, err := Verify(&VerifyInput{
			Tree:        tree,
			RootTarget:  p,
			RootDraft:   q,
			Targets:     [][]float64{p1, p1, p1, p1},
			Drafts:      [][]float64{q1, q1, nil, nil},
			Temperature: 1,
			Rand:        verifyRNG,
		})
		if err != nil {
			t.Fatalf("Verify: %v", err)
		}
		first := res.BonusToken
		if res.AcceptedLen > 0 {
			first = res.AcceptedTokens[0]
			if res.AcceptedLen >= 2 {
				deepAccepts++
			}
		}
		if res.BonusFromResidual && res.AcceptedLen == 1 {
			residualBonuses++
		}
		counts[first]++
	}

	assertDistributionMatch(t, counts, p, trials, 13.277, 0.012)
	if deepAccepts == 0 || residualBonuses == 0 {
		t.Fatalf("expected both deep accepts (%d) and root residual bonuses (%d)", deepAccepts, residualBonuses)
	}
	t.Logf("multi-branch: deep accepts %.2f%%, root residual bonuses %.2f%%",
		100*float64(deepAccepts)/trials, 100*float64(residualBonuses)/trials)
}

func assertDistributionMatch(t *testing.T, counts []int, target []float64, trials int, chiCritical, tvdBound float64) {
	t.Helper()
	observed := make([]float64, len(target))
	for i, c := range counts {
		observed[i] = float64(c) / float64(trials)
	}
	tvd := TVD(observed, target)
	chi := ChiSquare(counts, target, trials)
	t.Logf("observed=%v target=%v TVD=%.5f chi2=%.3f (critical %.3f)",
		roundSlice(observed), target, tvd, chi, chiCritical)
	if tvd > tvdBound {
		t.Fatalf("TVD %.5f exceeds bound %.5f: distribution not converging to target", tvd, tvdBound)
	}
	if chi > chiCritical {
		t.Fatalf("chi-square %.3f exceeds critical %.3f at alpha=0.01", chi, chiCritical)
	}
}

func roundSlice(s []float64) []float64 {
	out := make([]float64, len(s))
	for i, v := range s {
		out[i] = math.Round(v*10000) / 10000
	}
	return out
}

// TestMultiBranchResidualScripted deterministically drives the residual
// iteration: reject sibling 1, then accept sibling 2; and reject both to draw a
// residual bonus token.
func TestMultiBranchResidualScripted(t *testing.T) {
	const V = 4
	p := []float64{0.50, 0.30, 0.15, 0.05} // level-1 target
	q := []float64{0.20, 0.50, 0.20, 0.10} // level-1 draft
	rootP := []float64{0.5, 0.2, 0.2, 0.1}
	rootQ := []float64{0.4, 0.3, 0.2, 0.1}

	build := func() *DraftTree {
		// root token 0; level-1 siblings token 1 (node1) and token 2 (node2).
		tree, err := NewDraftTree([]int{0, 1, 2}, []int{-1, 0, 0})
		if err != nil {
			t.Fatal(err)
		}
		return tree
	}

	// Scenario A: root accept (u=0.1); reject x=1 (u=0.7 > 0.6); accept x=2
	// (u=0.5 < 0.75); leaf bonus drawn from Targets[2].
	rngA := &scriptedRNG{t: t, draws: []float64{0.1, 0.7, 0.5, 0.0}}
	resA, err := Verify(&VerifyInput{
		Tree:        build(),
		RootTarget:  rootP,
		RootDraft:   rootQ,
		Targets:     [][]float64{p, p, p},
		Drafts:      [][]float64{q, nil, nil},
		Temperature: 1,
		Rand:        rngA,
	})
	if err != nil {
		t.Fatalf("Verify A: %v", err)
	}
	if !reflect.DeepEqual(resA.AcceptedFlat, []int{0, 2}) || resA.AcceptedLen != 2 {
		t.Fatalf("scenario A accepted path = %v, want [0 2]", resA.AcceptedFlat)
	}
	if resA.BonusFromResidual {
		t.Fatal("scenario A bonus must come from the leaf target, not residuals")
	}
	if rngA.pos != len(rngA.draws) {
		t.Fatalf("scenario A consumed %d of %d random draws", rngA.pos, len(rngA.draws))
	}

	// Scenario B: root accept; reject x=1 (0.7); reject x=2 (0.8 > 0.75).
	// After both matched-mass subtractions the pointwise residual
	// max(0, rt-rd) is concentrated entirely on token 0, so the bonus is
	// deterministically token 0 regardless of the bonus draw.
	rngB := &scriptedRNG{t: t, draws: []float64{0.1, 0.7, 0.8, 0.95}}
	resB, err := Verify(&VerifyInput{
		Tree:        build(),
		RootTarget:  rootP,
		RootDraft:   rootQ,
		Targets:     [][]float64{p, p, p},
		Drafts:      [][]float64{q, nil, nil},
		Temperature: 1,
		Rand:        rngB,
	})
	if err != nil {
		t.Fatalf("Verify B: %v", err)
	}
	if !reflect.DeepEqual(resB.AcceptedFlat, []int{0}) || resB.AcceptedLen != 1 {
		t.Fatalf("scenario B accepted path = %v, want [0]", resB.AcceptedFlat)
	}
	if !resB.BonusFromResidual || resB.BonusToken != 0 {
		t.Fatalf("scenario B bonus = %d (residual=%v), want token 0 from residual",
			resB.BonusToken, resB.BonusFromResidual)
	}
	if rngB.pos != len(rngB.draws) {
		t.Fatalf("scenario B consumed %d of %d random draws", rngB.pos, len(rngB.draws))
	}

	// Scenario C: zero draft mass on the candidate forces rejection even when
	// target mass is positive; the bonus comes from the untouched residual.
	zeroQ := []float64{0, 1, 0, 0}
	// Root proposes token 0, which has zero draft probability under zeroQ.
	treeC, err := NewDraftTree([]int{0}, []int{-1})
	if err != nil {
		t.Fatal(err)
	}
	// First draw is the acceptance test (any value >= 0 forces rejection when
	// q(x)=0); second draw samples the residual bonus token.
	rngC := &scriptedRNG{t: t, draws: []float64{0.5, 0.0}}
	resC, err := Verify(&VerifyInput{
		Tree:        treeC,
		RootTarget:  p,
		RootDraft:   zeroQ,
		Targets:     [][]float64{p},
		Drafts:      [][]float64{nil},
		Temperature: 1,
		Rand:        rngC,
	})
	if err != nil {
		t.Fatalf("Verify C: %v", err)
	}
	if resC.AcceptedLen != 0 || !resC.BonusFromResidual || resC.BonusToken != 0 {
		t.Fatalf("zero draft mass: result=%+v, want residual bonus token 0", resC)
	}
}

// TestGreedyExactMatch compares T=0 tree verification against a standalone
// target greedy decoder over hundreds of tokens with randomized adversarial
// draft trees.
func TestGreedyExactMatch(t *testing.T) {
	const (
		V          = 6
		dimRounds  = 400
		minEmitted = 240
	)
	rng := rand.New(rand.NewSource(777))

	targetDist := func(last int) []float64 {
		d := make([]float64, V)
		greedy := (last*7 + 3) % V
		d[greedy] = 0.6
		for i := range d {
			if i != greedy {
				d[i] = 0.4 / (V - 1)
			}
		}
		return d
	}

	reference := []int{5} // initial last token
	spec := []int{5}

	for round := 0; round < dimRounds && len(spec) < minEmitted; round++ {
		// Build a random draft tree of depth 1-3, proposing tokens that are
		// frequently wrong, to force both accept and reject paths.
		tree, targets, drafts := randomGreedyTree(t, rng, V, targetDist, spec[len(spec)-1])
		rootDist := targetDist(spec[len(spec)-1])
		prefixBefore := len(spec)
		res, err := Verify(&VerifyInput{
			Tree:        tree,
			PrefixLen:   prefixBefore,
			RootTarget:  rootDist,
			RootDraft:   uniformDist(V),
			Targets:     targets,
			Drafts:      drafts,
			Temperature: 0,
		})
		if err != nil {
			t.Fatalf("greedy Verify round %d: %v", round, err)
		}
		if res.AcceptedLen+1 < 1 {
			t.Fatal("greedy round must always emit at least the bonus token")
		}

		// Standalone target greedy emits exactly the same number of tokens this
		// round: argmax after each emitted token, no draft tree involved.
		emitted := append(append([]int{}, res.AcceptedTokens...), res.BonusToken)
		for _, wantTok := range emitted {
			refDist := targetDist(reference[len(reference)-1])
			refTok, err := ArgMax(refDist)
			if err != nil {
				t.Fatal(err)
			}
			if refTok != wantTok {
				t.Fatalf("round %d greedy mismatch: tree verification emitted %d, target greedy gives %d",
					round, wantTok, refTok)
			}
			reference = append(reference, refTok)
		}

		spec = append(spec, res.AcceptedTokens...)
		spec = append(spec, res.BonusToken)
		if res.NewPrefixLen != len(spec) {
			t.Fatalf("NewPrefixLen = %d, want %d", res.NewPrefixLen, len(spec))
		}
	}

	if !reflect.DeepEqual(spec, reference[:len(spec)]) {
		firstDiff := 0
		for firstDiff < len(spec) && spec[firstDiff] == reference[firstDiff] {
			firstDiff++
		}
		t.Fatalf("greedy output diverges at token %d: spec=%v reference=%v", firstDiff, spec, reference[:len(spec)])
	}
	if len(spec) < minEmitted {
		t.Fatalf("only emitted %d tokens, wanted >= %d", len(spec), minEmitted)
	}
}

// randomGreedyTree builds a small random tree using uniform draft proposals.
// Targets[j] is the true target distribution after node j; Drafts[j] is a
// uniform proposal used for the node's children.
func randomGreedyTree(t *testing.T, rng *rand.Rand, V int, targetDist func(int) []float64, last int) (*DraftTree, [][]float64, [][]float64) {
	t.Helper()
	// Build a depth-bounded tree by attaching each new node to an existing
	// parent, tracking each node's own token for its target distribution.
	tokens := []int{rng.Intn(V)}
	parents := []int{-1}
	maxNodes := 2 + rng.Intn(5)
	for len(tokens) < maxNodes {
		parent := rng.Intn(len(tokens))
		tokens = append(tokens, rng.Intn(V))
		parents = append(parents, parent)
	}

	tree, err := NewDraftTree(tokens, parents)
	if err != nil {
		t.Fatalf("random tree invalid: %v", err)
	}
	// Map original node target distributions into canonical order.
	origDist := make([][]float64, len(tokens))
	for j := range tokens {
		// Targets[j] conditions on node j's own token.
		origDist[j] = targetDist(tokens[j])
	}
	k := tree.Len()
	targets := make([][]float64, k)
	drafts := make([][]float64, k)
	for flat := 0; flat < k; flat++ {
		targets[flat] = origDist[tree.OriginalIndex(flat)]
		if len(tree.Children(flat)) > 0 {
			drafts[flat] = uniformDist(V)
		}
	}
	return tree, targets, drafts
}

func TestSoftmaxAndCategorical(t *testing.T) {
	// T=0 gives a deterministic one-hot greedy distribution with smallest-index
	// tie breaking.
	hot, err := Softmax([]float64{1, 3, 3, 0}, 0)
	if err != nil {
		t.Fatal(err)
	}
	if !reflect.DeepEqual(hot, []float64{0, 1, 0, 0}) {
		t.Fatalf("T=0 softmax = %v, want one-hot on index 1", hot)
	}

	warm, err := Softmax([]float64{1, 2, 3}, 1)
	if err != nil {
		t.Fatal(err)
	}
	sum := 0.0
	for _, p := range warm {
		if p <= 0 {
			t.Fatalf("softmax produced non-positive mass %v", warm)
		}
		sum += p
	}
	if math.Abs(sum-1) > 1e-12 {
		t.Fatalf("softmax masses sum to %v, want 1", sum)
	}
	if !(warm[2] > warm[1] && warm[1] > warm[0]) {
		t.Fatalf("softmax ordering wrong: %v", warm)
	}

	if _, err := Softmax([]float64{1}, -1); err == nil {
		t.Fatal("negative temperature must error")
	}

	// Deterministic categorical sampling boundaries.
	d := []float64{0.2, 0.5, 0.3}
	cases := []struct {
		u    float64
		want int
	}{
		{0.0, 0}, {0.19, 0}, {0.2, 1}, {0.69, 1}, {0.7, 2}, {0.999, 2},
	}
	for _, tc := range cases {
		got, err := SampleCategorical(d, tc.u)
		if err != nil {
			t.Fatal(err)
		}
		if got != tc.want {
			t.Fatalf("SampleCategorical(u=%v) = %d, want %d", tc.u, got, tc.want)
		}
	}
	if _, err := SampleCategorical(d, 1); err == nil {
		t.Fatal("u=1 must be rejected")
	}

	if _, err := Normalize([]float64{0, 0}); err == nil {
		t.Fatal("all-zero normalization must error")
	}
	n, err := Normalize([]float64{2, 2, 4})
	if err != nil {
		t.Fatal(err)
	}
	if !reflect.DeepEqual(roundSlice(n), []float64{0.25, 0.25, 0.5}) {
		t.Fatalf("Normalize = %v", n)
	}

	if tvd := TVD([]float64{0.5, 0.5}, []float64{1, 0}); math.Abs(tvd-0.5) > 1e-12 {
		t.Fatalf("TVD = %v, want 0.5", tvd)
	}
}

func TestVerifyInputValidation(t *testing.T) {
	tree, err := NewDraftTree([]int{0, 1}, []int{-1, 0})
	if err != nil {
		t.Fatal(err)
	}
	good := func() *VerifyInput {
		return &VerifyInput{
			Tree:        tree,
			RootTarget:  []float64{0.6, 0.4},
			RootDraft:   []float64{0.5, 0.5},
			Targets:     [][]float64{{0.6, 0.4}, {0.6, 0.4}},
			Drafts:      [][]float64{{0.5, 0.5}, nil},
			Temperature: 1,
			Rand:        rand.New(rand.NewSource(1)),
		}
	}
	if _, err := Verify(good()); err != nil {
		t.Fatalf("valid input rejected: %v", err)
	}

	noRand := good()
	noRand.Rand = nil
	if _, err := Verify(noRand); err == nil {
		t.Fatal("stochastic verification without Rand must error")
	}

	badTarget := good()
	badTarget.RootTarget = []float64{0.5, 0.4}
	if _, err := Verify(badTarget); err == nil {
		t.Fatal("non-normalized target must error")
	}

	badVocab := good()
	badVocab.Targets[1] = []float64{1}
	if _, err := Verify(badVocab); err == nil {
		t.Fatal("vocabulary size mismatch must error")
	}

	greedyNoRand := good()
	greedyNoRand.Temperature = 0
	greedyNoRand.Rand = nil
	if _, err := Verify(greedyNoRand); err != nil {
		t.Fatalf("greedy verification must not require Rand: %v", err)
	}
}
