package qstats

import (
	"fmt"
	"math"
	"sort"
)

// Row is one sample record keyed by column name. Missing keys are treated as
// NULL.
type Row map[string]any

// Config configures whole-catalog construction from a sample table.
type Config struct {
	// MCVSize is the per-column MCV limit (default 128).
	MCVSize int
	// HistBuckets is the per-column equi-depth bucket target (default 32).
	HistBuckets int
	// HLLPrecision is the per-column HLL precision (default 14).
	HLLPrecision uint8
	// JointMCVSize is the joint MCV combination limit (default 256).
	JointMCVSize int
	// JointHLLPrecision is the joint HLL precision (default 14).
	JointHLLPrecision uint8
	// JointGroups lists explicit column tuples to build joint stats for.
	JointGroups [][]string
	// CorrDecayLambda is the exponential decay rate in the dependency
	// correction w_ind = exp(-lambda * d) (default 3.0).
	CorrDecayLambda float64
}

// DefaultConfig returns the recommended catalog construction configuration:
// 128 MCV entries, 32 histogram buckets, HLL precision 14, 256 joint MCV
// combinations and decay lambda 3.
func DefaultConfig() Config {
	return Config{
		MCVSize:           DefaultMCVSize,
		HistBuckets:       DefaultHistBuckets,
		HLLPrecision:      DefaultHLLPrecision,
		JointMCVSize:      DefaultJointMCVSize,
		JointHLLPrecision: DefaultHLLPrecision,
		CorrDecayLambda:   DefaultCorrDecayLambda,
	}
}

func (cfg Config) withDefaults() Config {
	if cfg.MCVSize <= 0 {
		cfg.MCVSize = DefaultMCVSize
	}
	if cfg.HistBuckets <= 0 {
		cfg.HistBuckets = DefaultHistBuckets
	}
	if cfg.HLLPrecision == 0 {
		cfg.HLLPrecision = DefaultHLLPrecision
	}
	if cfg.JointMCVSize <= 0 {
		cfg.JointMCVSize = DefaultJointMCVSize
	}
	if cfg.JointHLLPrecision == 0 {
		cfg.JointHLLPrecision = DefaultHLLPrecision
	}
	if cfg.CorrDecayLambda <= 0 {
		cfg.CorrDecayLambda = DefaultCorrDecayLambda
	}
	return cfg
}

// Catalog is an importable statistics catalog consumed by the planner.
// It holds immutable single-column and multi-column statistics and provides
// selectivity estimation for predicate trees.
type Catalog struct {
	columns     map[string]*ColumnStats
	joints      map[string]*MultiColumnStats
	decayLambda float64
}

// NewCatalog creates an empty catalog with default correction parameters.
func NewCatalog() *Catalog {
	return &Catalog{
		columns:     make(map[string]*ColumnStats),
		joints:      make(map[string]*MultiColumnStats),
		decayLambda: DefaultCorrDecayLambda,
	}
}

// SetCorrDecayLambda overrides the exponential decay rate used by the
// multi-column dependency correction.
func (c *Catalog) SetCorrDecayLambda(lambda float64) {
	if lambda >= 0 {
		c.decayLambda = lambda
	}
}

// AddColumn registers column statistics.
func (c *Catalog) AddColumn(cs *ColumnStats) {
	if cs != nil {
		c.columns[cs.Name] = cs
	}
}

// Column returns the statistics for a column.
func (c *Catalog) Column(name string) (*ColumnStats, bool) {
	cs, ok := c.columns[name]
	return cs, ok
}

// AddJoint registers multi-column statistics. The lookup key is the sorted
// column set, so query order does not matter; FD directions are retained in
// the snapshot.
func (c *Catalog) AddJoint(j *MultiColumnStats) {
	if j != nil && len(j.Columns) > 0 {
		c.joints[jointSetKey(j.Columns)] = j
	}
}

// Joint returns joint statistics covering exactly the given column set.
func (c *Catalog) Joint(columns ...string) (*MultiColumnStats, bool) {
	j, ok := c.joints[jointSetKey(columns)]
	return j, ok
}

func jointSetKey(columns []string) string {
	names := append([]string(nil), columns...)
	sort.Strings(names)
	key := ""
	for i, n := range names {
		if i > 0 {
			key += "\x00"
		}
		key += n
	}
	return key
}

// BuildCatalog constructs a catalog from an in-memory sample table. Every
// column appearing in the rows gets single-column stats; joint stats are
// built for cfg.JointGroups or, by default, for every column pair.
func BuildCatalog(rows []Row, cfg Config) (*Catalog, error) {
	cfg = cfg.withDefaults()
	cat := NewCatalog()
	cat.decayLambda = cfg.CorrDecayLambda

	seen := make(map[string]struct{})
	for _, row := range rows {
		for name := range row {
			seen[name] = struct{}{}
		}
	}
	names := make([]string, 0, len(seen))
	for name := range seen {
		names = append(names, name)
	}
	sort.Strings(names)

	builders := make(map[string]*ColumnBuilder, len(names))
	for _, name := range names {
		builders[name] = NewColumnBuilder(name,
			WithMCVSize(cfg.MCVSize),
			WithHistBuckets(cfg.HistBuckets),
			WithHLLPrecision(cfg.HLLPrecision))
	}
	for _, row := range rows {
		for _, name := range names {
			builders[name].Add(row[name])
		}
	}
	for _, name := range names {
		cat.AddColumn(builders[name].Finish())
	}

	groups := append([][]string(nil), cfg.JointGroups...)
	if len(groups) == 0 {
		// Default: joint MCV + FD for every column pair so correlated
		// conjunctions can be corrected.
		for i := 0; i < len(names); i++ {
			for k := i + 1; k < len(names); k++ {
				groups = append(groups, []string{names[i], names[k]})
			}
		}
	}
	for _, group := range groups {
		if len(group) < 2 {
			continue
		}
		jb := NewJointBuilder(group,
			WithJointMCVSize(cfg.JointMCVSize),
			WithJointHLLPrecision(cfg.JointHLLPrecision))
		for _, row := range rows {
			tuple := make([]any, len(group))
			for i, col := range group {
				tuple[i] = row[col]
			}
			if err := jb.Add(tuple); err != nil {
				return nil, err
			}
		}
		cat.AddJoint(jb.Finish())
	}
	return cat, nil
}

// Estimate is the package-level entry point: it returns the estimated
// selectivity in [0,1] for p against catalog c.
func Estimate(p *Pred, c *Catalog) (float64, error) {
	return c.Selectivity(p)
}

// Selectivity estimates the fraction of rows matched by p. All results are
// clamped to [0,1]; unknown columns or malformed predicates return an error.
func (c *Catalog) Selectivity(p *Pred) (float64, error) {
	if p == nil {
		return 0, fmt.Errorf("qstats: nil predicate")
	}
	s, err := c.eval(p)
	if err != nil {
		return 0, err
	}
	return clamp01(s), nil
}

// Cardinality converts selectivity into an estimated row count for a table
// of rowCount rows.
func (c *Catalog) Cardinality(p *Pred, rowCount int64) (int64, error) {
	if rowCount < 0 {
		return 0, fmt.Errorf("qstats: negative row count %d", rowCount)
	}
	sel, err := c.Selectivity(p)
	if err != nil {
		return 0, err
	}
	card := int64(math.Round(sel * float64(rowCount)))
	if card > rowCount {
		card = rowCount
	}
	return card, nil
}

func (c *Catalog) eval(p *Pred) (float64, error) {
	switch p.Kind {
	case PredAtom:
		return c.evalAtom(p.Atom)
	case PredNot:
		if len(p.Args) != 1 {
			return 0, fmt.Errorf("qstats: NOT predicate requires one child")
		}
		child, err := c.eval(p.Args[0])
		if err != nil {
			return 0, err
		}
		return clamp01(1 - child), nil
	case PredAnd:
		return c.evalAnd(p)
	case PredOr:
		return c.evalOr(p)
	default:
		return 0, fmt.Errorf("qstats: unknown predicate kind %d", p.Kind)
	}
}

func (c *Catalog) evalAtom(a *Atom) (float64, error) {
	if a == nil {
		return 0, fmt.Errorf("qstats: nil atom")
	}
	if a.Op == OpColNotDistinct || a.Op == OpColDistinct {
		return c.evalCrossColumn(a)
	}
	cs, ok := c.columns[a.Column]
	if !ok {
		return 0, fmt.Errorf("%w: %q", ErrUnknownColumn, a.Column)
	}
	return cs.SelectivityAtom(a), nil
}

// evalCrossColumn estimates col1 IS [NOT] DISTINCT FROM col2 using joint
// MCV exact equal combinations plus a bounded residual density heuristic.
func (c *Catalog) evalCrossColumn(a *Atom) (float64, error) {
	cs1, ok1 := c.columns[a.Column]
	cs2, ok2 := c.columns[a.Column2]
	if !ok1 {
		return 0, fmt.Errorf("%w: %q", ErrUnknownColumn, a.Column)
	}
	if !ok2 {
		return 0, fmt.Errorf("%w: %q", ErrUnknownColumn, a.Column2)
	}

	equal := 0.0
	if j, ok := c.Joint(a.Column, a.Column2); ok {
		i1 := indexOfColumn(j.Columns, a.Column)
		i2 := indexOfColumn(j.Columns, a.Column2)
		exact := int64(0)
		for _, e := range j.MCV.Entries {
			if valuesEqual(e.Values[i1], e.Values[i2]) {
				exact += e.Count
			}
		}
		if j.N > 0 {
			equal += float64(exact) / float64(j.N)
		}
		mcvMass := 0.0
		if j.N > 0 {
			mcvMass = float64(j.MCV.Mass) / float64(j.N)
		}
		ndv := math.Max(float64(cs1.NDV), float64(cs2.NDV))
		if ndv < 1 {
			ndv = 1
		}
		equal += (1 - mcvMass) * (1 / ndv)
		equal = clamp01(equal)
	} else {
		ndv := math.Max(float64(cs1.NDV), float64(cs2.NDV))
		if ndv < 1 {
			ndv = 1
		}
		equal = clamp01(1 / ndv)
	}
	if a.Op == OpColDistinct {
		return clamp01(1 - equal), nil
	}
	return equal, nil
}

// evalAnd handles the common planner shape: a conjunction of atoms. It
// groups atoms by column, merges same-column constraints, computes accurate
// marginal selectivities and applies the dependency-decay joint correction
// when joint statistics exist. Mixed trees containing nested Or/Not are
// evaluated recursively and combined by independence as a safe fallback.
func (c *Catalog) evalAnd(p *Pred) (float64, error) {
	var atoms []*Atom
	var complexChildren []*Pred
	var walk func(*Pred)
	walk = func(q *Pred) {
		switch q.Kind {
		case PredAnd:
			for _, ch := range q.Args {
				walk(ch)
			}
		case PredAtom:
			atoms = append(atoms, q.Atom)
		default:
			complexChildren = append(complexChildren, q)
		}
	}
	walk(p)

	result := 1.0
	if len(atoms) > 0 {
		s, err := c.conjunctionSelectivity(atoms)
		if err != nil {
			return 0, err
		}
		result = s
	}
	for _, q := range complexChildren {
		s, err := c.eval(q)
		if err != nil {
			return 0, err
		}
		result *= s
	}
	return clamp01(result), nil
}

// evalOr estimates disjunction via inclusion-exclusion over the atom leaves,
// routing every subset through the correlation-aware conjunction engine.
func (c *Catalog) evalOr(p *Pred) (float64, error) {
	var atoms []*Atom
	var complexChildren []*Pred
	var walk func(*Pred)
	walk = func(q *Pred) {
		switch q.Kind {
		case PredOr:
			for _, ch := range q.Args {
				walk(ch)
			}
		case PredAtom:
			atoms = append(atoms, q.Atom)
		default:
			complexChildren = append(complexChildren, q)
		}
	}
	walk(p)

	if len(complexChildren) > 0 || len(atoms) == 0 {
		prodComplement := 1.0
		for _, ch := range p.Args {
			s, err := c.eval(ch)
			if err != nil {
				return 0, err
			}
			prodComplement *= 1 - s
		}
		return clamp01(1 - prodComplement), nil
	}

	k := len(atoms)
	maxSingle := 0.0
	for _, a := range atoms {
		s, err := c.evalAtom(a)
		if err != nil {
			return 0, err
		}
		if s > maxSingle {
			maxSingle = s
		}
	}

	if k > 12 {
		prodComplement := 1.0
		for _, a := range atoms {
			s, _ := c.evalAtom(a)
			prodComplement *= 1 - s
		}
		return clamp01(math.Max(1-prodComplement, maxSingle)), nil
	}

	ie := 0.0
	for mask := 1; mask < 1<<k; mask++ {
		subset := make([]*Atom, 0, bitsPopcount(mask))
		pop := 0
		for i := 0; i < k; i++ {
			if mask&(1<<i) != 0 {
				subset = append(subset, atoms[i])
				pop++
			}
		}
		s, err := c.conjunctionSelectivity(subset)
		if err != nil {
			return 0, err
		}
		if pop%2 == 1 {
			ie += s
		} else {
			ie -= s
		}
	}
	return clamp01(math.Max(ie, maxSingle)), nil
}

func bitsPopcount(x int) int {
	n := 0
	for x != 0 {
		x &= x - 1
		n++
	}
	return n
}

// colEstimate bundles the per-column normalized condition and its marginals.
type colEstimate struct {
	name     string
	cond     *Cond
	sel      float64
	histRate float64
}

// conjunctionSelectivity is the core multi-column estimator:
//
//  1. Each column group is merged into one Cond and estimated with exact MCV
//     hits plus cross-bucket linear interpolation (marginals s_i).
//  2. The independence baseline is p_ind = prod(s_i).
//  3. Joint MCV gives an exact matched-combination mass p_joint_mcv and
//     coverage M; the residual population uses the histogram match rates.
//  4. The independence weight decays exponentially with the functional
//     dependency degree d: w_ind = exp(-lambda*d); the estimate blends the
//     independence baseline with the joint-MCV/FD model.
//  5. The result is bounded by the smallest marginal (AND monotonicity) and
//     clamped to [0,1].
func (c *Catalog) conjunctionSelectivity(atoms []*Atom) (float64, error) {
	if len(atoms) == 0 {
		return 1, nil
	}
	groups := make(map[string][]*Atom)
	var order []string
	var cross []*Atom
	for _, a := range atoms {
		if a.Op == OpColNotDistinct || a.Op == OpColDistinct {
			cross = append(cross, a)
			continue
		}
		if _, ok := c.columns[a.Column]; !ok {
			return 0, fmt.Errorf("%w: %q", ErrUnknownColumn, a.Column)
		}
		if _, seen := groups[a.Column]; !seen {
			order = append(order, a.Column)
		}
		groups[a.Column] = append(groups[a.Column], a)
	}

	ests := make([]colEstimate, 0, len(order))
	pInd := 1.0
	upper := 1.0
	for _, name := range order {
		cs := c.columns[name]
		cond := cs.BuildCond(groups[name])
		sel := cs.SelectCond(cond)
		histRate := cs.HistFraction(cond)
		ests = append(ests, colEstimate{name: name, cond: cond, sel: sel, histRate: histRate})
		pInd *= sel
		if sel < upper {
			upper = sel
		}
	}

	for _, a := range cross {
		s, err := c.evalCrossColumn(a)
		if err != nil {
			return 0, err
		}
		pInd *= s
		if s < upper {
			upper = s
		}
	}

	if len(ests) == 0 {
		return clamp01(math.Min(pInd, upper)), nil
	}

	names := make([]string, 0, len(ests))
	condByCol := make(map[string]*Cond, len(ests))
	for _, e := range ests {
		names = append(names, e.name)
		condByCol[e.name] = e.cond
	}

	joint, hasJoint := c.Joint(names...)
	if !hasJoint {
		return clamp01(math.Min(pInd, upper)), nil
	}

	dependency := joint.DependencyDegree()

	jointMCVHit := 0.0
	for _, entry := range joint.MCV.Entries {
		if joint.entryMatches(entry, condByCol) {
			jointMCVHit += float64(entry.Count)
		}
	}
	pJointMCV := 0.0
	mcvCoverage := 0.0
	if joint.N > 0 {
		pJointMCV = jointMCVHit / float64(joint.N)
		mcvCoverage = float64(joint.MCV.Mass) / float64(joint.N)
	}

	// Residual (non-joint-MCV) conjunction rate from post-MCV histogram rates.
	residualIndep := 1.0
	for _, e := range ests {
		residualIndep *= e.histRate
	}
	pJointModel := pJointMCV + (1-mcvCoverage)*residualIndep

	// Exponential-decay correlation correction: at d=0 the independence
	// baseline is trusted; as d approaches 1 its weight decays to exp(-lambda).
	wIndependence := math.Exp(-c.decayLambda * dependency)
	corrected := wIndependence*pInd + (1-wIndependence)*pJointModel

	// Conjunction monotonicity: the answer cannot exceed any conjunct's
	// marginal selectivity, and never leaves [0,1].
	corrected = math.Min(corrected, upper)
	return clamp01(corrected), nil
}
