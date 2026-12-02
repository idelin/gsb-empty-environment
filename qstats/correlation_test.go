package qstats_test

import (
	"fmt"
	"math"
	"math/rand"
	"testing"

	"prescreen.local/ps-0fd6a74862/qstats"
)

func marginalOnlyCatalog(rows []qstats.Row, cols []string) *qstats.Catalog {
	cat := qstats.NewCatalog()
	for _, name := range cols {
		cat.AddColumn(qstats.BuildColumn(name, columnValues(rows, name),
			qstats.WithMCVSize(128), qstats.WithHistBuckets(32)))
	}
	return cat
}

func TestCorrelatedConjunctionCorrection(t *testing.T) {
	rows := correlatedRows(120_000)
	cat, err := qstats.BuildCatalog(rows, qstats.DefaultConfig())
	if err != nil {
		t.Fatal(err)
	}

	jPC, ok := cat.Joint("province", "city")
	if !ok {
		t.Fatal("missing province/city joint stats")
	}
	if d, _ := jPC.FDDegree("city", "province"); d < 0.999 {
		t.Fatalf("city->province FD=%.4f want ~1", d)
	}
	if jPC.DependencyDegree() < 0.999 {
		t.Fatalf("joint dependency degree=%.4f want ~1", jPC.DependencyDegree())
	}
	jBM, ok := cat.Joint("brand", "model")
	if !ok {
		t.Fatal("missing brand/model joint stats")
	}
	if d, _ := jBM.FDDegree("model", "brand"); d < 0.999 {
		t.Fatalf("model->brand FD=%.4f want ~1", d)
	}

	// Joint MCV must contain the exact dominant combos.
	if !jointMCVHasCombo(jPC, map[string]any{"province": "广东", "city": "广州"}) {
		t.Fatal("joint MCV missing exact combo (广东,广州)")
	}

	naive := marginalOnlyCatalog(rows, []string{"province", "city", "brand", "model"})

	validPairs := [][2]string{
		{"广东", "广州"}, {"广东", "深圳"}, {"浙江", "杭州"}, {"江苏", "苏州"},
		{"四川", "成都"}, {"湖北", "武汉"}, {"陕西", "西安"},
		{"华为", "Mate60"}, {"小米", "RedmiK70"}, {"苹果", "iPhone15"}, {"比亚迪", "汉EV"},
	}
	for _, pair := range validPairs {
		colA, colB := "province", "city"
		if isBrandModelPair(pair[0]) {
			colA, colB = "brand", "model"
		}
		p := qstats.And(qstats.Eq(colA, pair[0]), qstats.Eq(colB, pair[1]))
		trueS := trueSelectivity(rows, p)
		corr := mustEstimate(t, cat, p)
		indep := mustEstimate(t, naive, p)
		if math.Abs(corr-trueS) > 0.012 {
			t.Errorf("valid %s/%s: corrected err %.4f (true=%.4f est=%.4f)", pair[0], pair[1], math.Abs(corr-trueS), trueS, corr)
		}
		if trueS > 0.03 {
			relCorr := math.Abs(corr-trueS) / trueS
			relInd := math.Abs(indep-trueS) / trueS
			if relCorr > 0.18 {
				t.Errorf("valid %s/%s: corrected relative error %.2f too large", pair[0], pair[1], relCorr)
			}
			if relInd < 0.4 {
				t.Errorf("valid %s/%s: naive independence should be strongly biased, rel err=%.2f", pair[0], pair[1], relInd)
			}
			if math.Abs(corr-trueS) >= 0.25*math.Abs(indep-trueS) {
				t.Errorf("valid %s/%s: correction did not reduce error enough: corr=%.4f indep=%.4f true=%.4f",
					pair[0], pair[1], math.Abs(corr-trueS), math.Abs(indep-trueS), trueS)
			}
		}
		t.Logf("valid  %s/%s true=%.4f indep=%.4f corr=%.4f", pair[0], pair[1], trueS, indep, corr)
	}

	impossiblePairs := [][2]string{
		{"广东", "杭州"}, {"江苏", "杭州"}, {"浙江", "广州"},
		{"四川", "武汉"}, {"湖北", "西安"}, {"陕西", "成都"},
		{"苹果", "汉EV"}, {"华为", "秦PLUS"}, {"小米", "iPhone16"},
	}
	for _, pair := range impossiblePairs {
		colA, colB := "province", "city"
		if isBrandModelPair(pair[0]) {
			colA, colB = "brand", "model"
		}
		p := qstats.And(qstats.Eq(colA, pair[0]), qstats.Eq(colB, pair[1]))
		trueS := trueSelectivity(rows, p)
		if trueS != 0 {
			t.Fatalf("fixture pair %s/%s should be impossible, true=%.6f", pair[0], pair[1], trueS)
		}
		corr := mustEstimate(t, cat, p)
		indep := mustEstimate(t, naive, p)
		if corr > 0.01 {
			t.Errorf("impossible %s/%s: corrected estimate %.4f too high (indep=%.4f)", pair[0], pair[1], corr, indep)
		}
		if corr >= indep {
			t.Errorf("impossible %s/%s: correction %.4f did not beat independence %.4f", pair[0], pair[1], corr, indep)
		}
		t.Logf("imposs %s/%s true=0 indep=%.4f corr=%.4f", pair[0], pair[1], indep, corr)
	}

	// Numeric strongly-correlated pair.
	nrows := numericCorrelatedRows(120_000)
	ncat, err := qstats.BuildCatalog(nrows, qstats.DefaultConfig())
	if err != nil {
		t.Fatal(err)
	}
	jn, ok := ncat.Joint("pid", "cid")
	if !ok {
		t.Fatal("missing pid/cid joint")
	}
	if d, _ := jn.FDDegree("cid", "pid"); d < 0.999 {
		t.Fatalf("cid->pid FD=%.4f want ~1", d)
	}
	for pi := 0; pi < 30; pi += 3 {
		nc := 4 + (pi*7)%9
		for ci := 0; ci < nc; ci += 2 {
			cid := pi*100 + ci
			p := qstats.And(qstats.Eq("pid", pi), qstats.Eq("cid", cid))
			trueS := trueSelectivity(nrows, p)
			est := mustEstimate(t, ncat, p)
			if math.Abs(est-trueS) > 0.015 {
				t.Errorf("numeric valid pid=%d cid=%d true=%.5f est=%.5f", pi, cid, trueS, est)
			}
		}
		other := (pi + 13) % 30
		pImp := qstats.And(qstats.Eq("pid", pi), qstats.Eq("cid", other*100))
		if s := mustEstimate(t, ncat, pImp); s > 0.01 {
			t.Errorf("numeric impossible pid=%d cid=%d -> %.4f", pi, other*100, s)
		}
	}
}

func jointMCVHasCombo(j *qstats.MultiColumnStats, want map[string]any) bool {
	for _, e := range j.MCV.Entries {
		if len(e.Values) != len(j.Columns) {
			continue
		}
		ok := true
		for col, val := range want {
			idx := -1
			for i, c := range j.Columns {
				if c == col {
					idx = i
					break
				}
			}
			if idx < 0 || !valuesEqualTest(e.Values[idx], val) {
				ok = false
				break
			}
		}
		if ok {
			return true
		}
	}
	return false
}

func isBrandModelPair(brand string) bool {
	_, ok := fixtureBrandWeight[brand]
	return ok
}

func TestDisjunctionEstimation(t *testing.T) {
	rows := correlatedRows(120_000)
	cat, err := qstats.BuildCatalog(rows, qstats.DefaultConfig())
	if err != nil {
		t.Fatal(err)
	}

	// OR of a province and one of its cities: city set is contained.
	p1 := qstats.Or(qstats.Eq("province", "广东"), qstats.Eq("city", "广州"))
	true1 := trueSelectivity(rows, p1)
	e1 := mustEstimate(t, cat, p1)
	provGD := mustEstimate(t, cat, qstats.Eq("province", "广东"))
	if math.Abs(e1-true1) > 0.02 {
		t.Errorf("contained OR: true=%.4f est=%.4f", true1, e1)
	}
	if e1+1e-9 < provGD {
		t.Errorf("OR %.4f below its largest disjunct %.4f", e1, provGD)
	}

	// Same-column OR collapses to IN via inclusion-exclusion.
	p2 := qstats.Or(qstats.Eq("province", "广东"), qstats.Eq("province", "浙江"))
	true2 := trueSelectivity(rows, p2)
	e2 := mustEstimate(t, cat, p2)
	if math.Abs(e2-true2) > 0.01 {
		t.Errorf("same-column OR: true=%.4f est=%.4f", true2, e2)
	}

	// OR over two correlated conjunctions (nested And children).
	p3 := qstats.Or(
		qstats.And(qstats.Eq("province", "广东"), qstats.Eq("city", "广州")),
		qstats.And(qstats.Eq("province", "浙江"), qstats.Eq("city", "杭州")),
	)
	true3 := trueSelectivity(rows, p3)
	e3 := mustEstimate(t, cat, p3)
	if math.Abs(e3-true3) > 0.02 {
		t.Errorf("nested AND-OR: true=%.4f est=%.4f", true3, e3)
	}

	// Mixed IN + equality across correlated columns.
	p4 := qstats.Or(qstats.In("city", "广州", "深圳"), qstats.Eq("province", "浙江"))
	true4 := trueSelectivity(rows, p4)
	e4 := mustEstimate(t, cat, p4)
	if math.Abs(e4-true4) > 0.02 {
		t.Errorf("IN/eq OR: true=%.4f est=%.4f", true4, e4)
	}

	// Plain cross-column atom OR routes through the corrected conjunction.
	p5 := qstats.Or(qstats.Eq("province", "江苏"), qstats.Eq("city", "南京"))
	true5 := trueSelectivity(rows, p5)
	e5 := mustEstimate(t, cat, p5)
	if math.Abs(e5-true5) > 0.02 {
		t.Errorf("cross-col OR: true=%.4f est=%.4f", true5, e5)
	}
	t.Logf("OR cases: contained true=%.4f est=%.4f | sameCol true=%.4f est=%.4f | nested true=%.4f est=%.4f | IN true=%.4f est=%.4f | cross true=%.4f est=%.4f",
		true1, e1, true2, e2, true3, e3, true4, e4, true5, e5)
}

func TestAllNullBoundary(t *testing.T) {
	rows := allNullRows(20_000)
	cat, err := qstats.BuildCatalog(rows, qstats.DefaultConfig())
	if err != nil {
		t.Fatal(err)
	}
	a, ok := cat.Column("a")
	if !ok {
		t.Fatal("column a missing")
	}
	if a.N != 20_000 || a.NullCount != 20_000 || a.NullFraction != 1 {
		t.Fatalf("all-null stats wrong: N=%d null=%d frac=%v", a.N, a.NullCount, a.NullFraction)
	}
	if a.MCV.Mass != 0 || a.Hist.Total != 0 || a.NDV != 0 {
		t.Fatalf("all-null should have empty MCV/hist/NDV: mcv=%d hist=%d ndv=%d", a.MCV.Mass, a.Hist.Total, a.NDV)
	}

	cases := []struct {
		name string
		p    *qstats.Pred
		want float64
	}{
		{"IS NULL", qstats.IsNull("a"), 1},
		{"IS NOT NULL", qstats.IsNotNull("a"), 0},
		{"eq literal", qstats.Eq("a", 1), 0},
		{"IN literal", qstats.In("a", 1, 2, 3), 0},
		{"range", qstats.Between("a", 1, 10), 0},
		{"NDF NULL", qstats.NotDistinctFrom("a", nil), 1},
		{"NDF literal", qstats.NotDistinctFrom("a", 1), 0},
		{"DF literal", qstats.DistinctFrom("a", 1), 1},
		{"DF NULL", qstats.DistinctFrom("a", nil), 0},
		{"AND two IS NULL", qstats.And(qstats.IsNull("a"), qstats.IsNull("b")), 1},
		{"OR two eq", qstats.Or(qstats.Eq("a", 1), qstats.Eq("b", 2)), 0},
		{"IS NULL AND eq contradiction", qstats.And(qstats.IsNull("a"), qstats.Eq("a", 1)), 0},
		{"NOT IS NULL", qstats.Not(qstats.IsNull("a")), 0},
		{"NOT eq", qstats.Not(qstats.Eq("a", 1)), 1},
	}
	for _, tc := range cases {
		got := mustEstimate(t, cat, tc.p)
		truth := trueSelectivity(rows, tc.p)
		if got < 0 || got > 1 {
			t.Errorf("%s: illegal estimate %v", tc.name, got)
		}
		if math.Abs(got-tc.want) > 1e-12 || math.Abs(truth-tc.want) > 1e-12 {
			t.Errorf("%s: est=%.6f want=%.1f truth=%.6f", tc.name, got, tc.want, truth)
		}
	}

	// Random trees on the all-NULL fixture must stay exact and bounded.
	rng := rand.New(rand.NewSource(2026))
	cols := []string{"a", "b"}
	for i := 0; i < 500; i++ {
		p := randomTreePred(rng, cols, 3)
		got := mustEstimate(t, cat, p)
		truth := trueSelectivity(rows, p)
		if got < 0 || got > 1 || math.IsNaN(got) {
			t.Fatalf("illegal estimate for %s: %v", p.String(), got)
		}
		if math.Abs(got-truth) > 1e-9 {
			t.Fatalf("all-null random pred %s: est=%.6f truth=%.6f", p.String(), got, truth)
		}
	}
}

func TestMonotonicityInvariants(t *testing.T) {
	skew := skewRows(120_000)
	skewCat, err := qstats.BuildCatalog(skew, qstats.DefaultConfig())
	if err != nil {
		t.Fatal(err)
	}
	bounds := []int{0, 1, 5, 10, 25, 50, 100, 200, 400, 800, 1200, 1600, 1999}
	for i := 1; i < len(bounds); i++ {
		lo, hi := bounds[i-1], bounds[i]
		sLo := mustEstimate(t, skewCat, qstats.Le("uid", lo))
		sHi := mustEstimate(t, skewCat, qstats.Le("uid", hi))
		if sLo > sHi+1e-12 {
			t.Errorf("LE monotone violated %d->%d: %.6f > %.6f", lo, hi, sLo, sHi)
		}
		gHi := mustEstimate(t, skewCat, qstats.Gt("uid", hi))
		gLo := mustEstimate(t, skewCat, qstats.Gt("uid", lo))
		if gHi > gLo+1e-12 {
			t.Errorf("GT monotone violated %d->%d: %.6f > %.6f", lo, hi, gHi, gLo)
		}
		b1 := mustEstimate(t, skewCat, qstats.Between("uid", lo, hi))
		b2 := mustEstimate(t, skewCat, qstats.Between("uid", lo, hi+10))
		if b1 > b2+1e-12 {
			t.Errorf("BETWEEN widening violated [%d,%d] vs [%d,%d]: %.6f > %.6f", lo, hi, lo, hi+10, b1, b2)
		}
	}

	corr := correlatedRows(60_000)
	corrCat, err := qstats.BuildCatalog(corr, qstats.DefaultConfig())
	if err != nil {
		t.Fatal(err)
	}
	rng := rand.New(rand.NewSource(77))
	provinces := []string{"广东", "浙江", "江苏", "四川", "湖北", "陕西"}
	cities := []string{"广州", "深圳", "杭州", "苏州", "成都", "武汉", "西安", "南京", "宁波"}
	for i := 0; i < 1500; i++ {
		a := qstats.Eq("province", provinces[rng.Intn(len(provinces))])
		b := qstats.Eq("city", cities[rng.Intn(len(cities))])
		sa := mustEstimate(t, corrCat, a)
		sb := mustEstimate(t, corrCat, b)
		sand := mustEstimate(t, corrCat, qstats.And(a, b))
		sor := mustEstimate(t, corrCat, qstats.Or(a, b))
		if sand > sa+1e-9 || sand > sb+1e-9 {
			t.Fatalf("AND monotonicity: and=%.6f a=%.6f b=%.6f", sand, sa, sb)
		}
		if sor < sa-1e-9 || sor < sb-1e-9 {
			t.Fatalf("OR monotonicity: or=%.6f a=%.6f b=%.6f", sor, sa, sb)
		}
	}
}

func TestEstimateBoundsFuzz(t *testing.T) {
	datasets := []struct {
		name string
		rows []qstats.Row
		cols []string
	}{
		{"skew", skewRows(20_000), []string{"uid", "channel"}},
		{"corr", correlatedRows(20_000), []string{"province", "city", "brand", "model"}},
		{"null", allNullRows(5_000), []string{"a", "b"}},
	}
	for _, ds := range datasets {
		cat, err := qstats.BuildCatalog(ds.rows, qstats.DefaultConfig())
		if err != nil {
			t.Fatal(err)
		}
		rng := rand.New(rand.NewSource(int64(len(ds.name) + 100)))
		for i := 0; i < 1000; i++ {
			p := randomTreePred(rng, ds.cols, 3)
			s, err := cat.Selectivity(p)
			if err != nil {
				t.Fatalf("%s pred %s: unexpected error %v", ds.name, p.String(), err)
			}
			if math.IsNaN(s) || s < 0 || s > 1 {
				t.Fatalf("%s pred %s: illegal selectivity %v", ds.name, p.String(), s)
			}
		}
	}
}

func TestStreamingBuildersCardinalityAndErrors(t *testing.T) {
	rows := skewRows(8_000)
	b := qstats.NewColumnBuilder("uid", qstats.WithMCVSize(64), qstats.WithHistBuckets(20))
	for _, r := range rows {
		b.Add(r["uid"])
	}
	streamed := b.Finish()
	sliced := qstats.BuildColumn("uid", columnValues(rows, "uid"),
		qstats.WithMCVSize(64), qstats.WithHistBuckets(20))
	if streamed.N != sliced.N || streamed.NullCount != sliced.NullCount ||
		streamed.MCV.Mass != sliced.MCV.Mass || len(streamed.MCV.Entries) != len(sliced.MCV.Entries) {
		t.Fatal("streaming vs slice column stats mismatch")
	}
	if streamed.MCV.Entries[0].Count != sliced.MCV.Entries[0].Count ||
		streamed.Hist.Total != sliced.Hist.Total {
		t.Fatal("streaming vs slice counts mismatch")
	}

	crows := correlatedRows(20_000)
	jb := qstats.NewJointBuilder([]string{"province", "city"}, qstats.WithJointMCVSize(64))
	tuples := make([][]any, len(crows))
	for i, r := range crows {
		tuples[i] = []any{r["province"], r["city"]}
		if err := jb.Add(tuples[i]); err != nil {
			t.Fatal(err)
		}
	}
	jStream := jb.Finish()
	jSlice, err := qstats.BuildJointStats([]string{"province", "city"}, tuples, qstats.WithJointMCVSize(64))
	if err != nil {
		t.Fatal(err)
	}
	if jStream.N != jSlice.N || jStream.MCV.Mass != jSlice.MCV.Mass || jStream.NDV != jSlice.NDV {
		t.Fatal("streaming vs slice joint stats mismatch")
	}

	cat, err := qstats.BuildCatalog(crows, qstats.DefaultConfig())
	if err != nil {
		t.Fatal(err)
	}
	p := qstats.Eq("city", "广州")
	sel := mustEstimate(t, cat, p)
	card, err := cat.Cardinality(p, int64(len(crows)))
	if err != nil {
		t.Fatal(err)
	}
	if card < 0 || card > int64(len(crows)) {
		t.Fatalf("cardinality %d out of range", card)
	}
	if math.Abs(float64(card)-sel*float64(len(crows))) > 1.5 {
		t.Fatalf("cardinality %d inconsistent with sel %.4f", card, sel)
	}

	if _, err := cat.Selectivity(qstats.Eq("ghost", 1)); err == nil {
		t.Fatal("expected unknown column error")
	}
	if _, err := qstats.BuildJointStats([]string{"x"}, [][]any{{1, 2}}); err == nil {
		t.Fatal("expected tuple width mismatch error")
	}
}

// randomTreePred builds a small random predicate tree with matching-type
// scalar literals for the given columns.
func randomTreePred(rng *rand.Rand, cols []string, depth int) *qstats.Pred {
	if depth <= 0 || rng.Intn(4) == 0 {
		return randomAtomPred(rng, cols)
	}
	switch rng.Intn(3) {
	case 0:
		return qstats.And(randomTreePred(rng, cols, depth-1), randomTreePred(rng, cols, depth-1))
	case 1:
		return qstats.Or(randomTreePred(rng, cols, depth-1), randomTreePred(rng, cols, depth-1))
	default:
		return qstats.Not(randomTreePred(rng, cols, depth-1))
	}
}

func randomAtomPred(rng *rand.Rand, cols []string) *qstats.Pred {
	col := cols[rng.Intn(len(cols))]
	// Numeric columns get numeric literals; string columns get strings.
	numericCol := col == "uid" || col == "amount" || col == "pid" || col == "cid" || col == "a" || col == "b"
	switch rng.Intn(10) {
	case 0:
		if numericCol {
			return qstats.Eq(col, rng.Intn(60))
		}
		return qstats.Eq(col, randomStringValue(rng, col))
	case 1:
		return qstats.Lt(col, rng.Intn(60))
	case 2:
		return qstats.Le(col, rng.Intn(60))
	case 3:
		return qstats.Gt(col, rng.Intn(60))
	case 4:
		return qstats.Ge(col, rng.Intn(60))
	case 5:
		if numericCol {
			return qstats.In(col, rng.Intn(60), rng.Intn(60), rng.Intn(60))
		}
		return qstats.In(col, randomStringValue(rng, col), randomStringValue(rng, col))
	case 6:
		return qstats.IsNull(col)
	case 7:
		return qstats.IsNotNull(col)
	case 8:
		if rng.Intn(2) == 0 {
			return qstats.NotDistinctFrom(col, nil)
		}
		if numericCol {
			return qstats.NotDistinctFrom(col, rng.Intn(60))
		}
		return qstats.NotDistinctFrom(col, randomStringValue(rng, col))
	default:
		lo := rng.Intn(30)
		return qstats.Between(col, lo, lo+rng.Intn(30)+1)
	}
}

func randomStringValue(rng *rand.Rand, col string) any {
	switch col {
	case "province":
		return []string{"广东", "浙江", "江苏", "四川", "湖北", "陕西"}[rng.Intn(6)]
	case "city":
		return []string{"广州", "深圳", "杭州", "苏州", "成都", "武汉", "西安", "南京", "宁波", "北京", "上海"}[rng.Intn(11)]
	case "brand":
		return []string{"华为", "小米", "苹果", "比亚迪"}[rng.Intn(4)]
	case "model":
		return []string{"Mate60", "Pura70", "Nova12", "Xiaomi14", "RedmiK70", "Civi4", "iPhone15", "iPhone15Pro", "iPhone16", "汉EV", "秦PLUS", "宋PLUS"}[rng.Intn(12)]
	case "channel":
		return []string{"web", "app", "store", "partner", "other"}[rng.Intn(5)]
	default:
		return fmt.Sprintf("v%d", rng.Intn(10))
	}
}
