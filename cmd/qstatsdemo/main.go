// Command qstatsdemo builds statistics for three representative datasets and
// compares true predicate selectivity against the independence baseline and
// the dependency-corrected qstats estimator. It is also a usage example for
// the qstats package.
package main

import (
	"fmt"
	"math"
	"math/rand"
	"os"

	"prescreen.local/ps-0fd6a74862/qstats"
)

func main() {
	if err := run(); err != nil {
		fmt.Fprintln(os.Stderr, "demo failed:", err)
		os.Exit(1)
	}
}

func run() error {
	skewRows := buildSkewRows(200_000)
	corrRows := buildCorrelatedRows(120_000)
	nullRows := buildAllNullRows(50_000)

	printSkewReport(skewRows)
	printCorrReport(corrRows)
	printNullReport(nullRows)
	return nil
}

// ---- dataset generators -------------------------------------------------

func buildSkewRows(n int) []qstats.Row {
	rng := rand.New(rand.NewSource(42))
	rows := make([]qstats.Row, n)
	channels := []string{"web", "app", "store", "partner", "other"}
	for i := range rows {
		// Strongly skewed integer key: small ids are hot.
		uid := int(math.Pow(rng.Float64(), 2.4) * 2000)
		amount := math.Round(rng.NormFloat64()*100 + 500)
		ch := channels[weightedChoice(rng, []float64{0.45, 0.3, 0.15, 0.07, 0.03})]
		rows[i] = qstats.Row{"uid": uid, "amount": amount, "channel": ch}
	}
	return rows
}

var provinceCities = map[string][]string{
	"广东": {"广州", "深圳", "东莞", "佛山", "珠海"},
	"浙江": {"杭州", "宁波", "温州", "嘉兴"},
	"江苏": {"南京", "苏州", "无锡", "常州", "南通"},
	"四川": {"成都", "绵阳", "德阳"},
	"湖北": {"武汉", "宜昌", "襄阳"},
	"陕西": {"西安", "咸阳", "宝鸡"},
}

var provinceWeight = map[string]float64{
	"广东": 0.30, "江苏": 0.22, "浙江": 0.18, "四川": 0.12, "湖北": 0.10, "陕西": 0.08,
}

var brandModels = map[string][]string{
	"华为":  {"Mate60", "Pura70", "Nova12"},
	"小米":  {"Xiaomi14", "RedmiK70", "Civi4"},
	"苹果":  {"iPhone15", "iPhone15Pro", "iPhone16"},
	"比亚迪": {"汉EV", "秦PLUS", "宋PLUS"},
}

var brandWeight = map[string]float64{
	"华为": 0.28, "小米": 0.26, "苹果": 0.24, "比亚迪": 0.22,
}

func buildCorrelatedRows(n int) []qstats.Row {
	rng := rand.New(rand.NewSource(7))
	provinces := sortedKeys(provinceWeight)
	brands := sortedKeys(brandWeight)
	rows := make([]qstats.Row, n)
	for i := range rows {
		prov := provinces[weightedChoice(rng, weightsOf(provinces, provinceWeight))]
		cities := provinceCities[prov]
		city := cities[weightedChoice(rng, uniformWeights(len(cities)))]
		brand := brands[weightedChoice(rng, weightsOf(brands, brandWeight))]
		models := brandModels[brand]
		model := models[weightedChoice(rng, uniformWeights(len(models)))]
		rows[i] = qstats.Row{"province": prov, "city": city, "brand": brand, "model": model}
	}
	return rows
}

func buildAllNullRows(n int) []qstats.Row {
	rows := make([]qstats.Row, n)
	for i := range rows {
		rows[i] = qstats.Row{"a": nil, "b": nil}
	}
	return rows
}

func weightedChoice(rng *rand.Rand, weights []float64) int {
	var sum float64
	for _, w := range weights {
		sum += w
	}
	r := rng.Float64() * sum
	var acc float64
	for i, w := range weights {
		acc += w
		if r <= acc {
			return i
		}
	}
	return len(weights) - 1
}

func uniformWeights(n int) []float64 {
	w := make([]float64, n)
	for i := range w {
		w[i] = 1
	}
	return w
}

func weightsOf(keys []string, m map[string]float64) []float64 {
	w := make([]float64, len(keys))
	for i, k := range keys {
		w[i] = m[k]
	}
	return w
}

func sortedKeys(m map[string]float64) []string {
	keys := make([]string, 0, len(m))
	for k := range m {
		keys = append(keys, k)
	}
	// Deterministic order via insertion-independent sort.
	for i := 0; i < len(keys); i++ {
		for j := i + 1; j < len(keys); j++ {
			if keys[j] < keys[i] {
				keys[i], keys[j] = keys[j], keys[i]
			}
		}
	}
	return keys
}

// ---- reporting ----------------------------------------------------------

type caseResult struct {
	name     string
	pred     *qstats.Pred
	trueSel  float64
	indepSel float64
	corrSel  float64
}

func trueSelectivity(rows []qstats.Row, p *qstats.Pred) float64 {
	// The demo predicates only use simple atoms/And/Or over Row maps;
	// evaluate with a tiny local matcher by reusing catalog-free scan via
	// qstats is not possible, so build a throwaway catalog-free evaluator
	// through the exported predicate tree is not exposed; instead count
	// via a hand-written matcher below.
	return scanMatch(rows, p)
}

func scanMatch(rows []qstats.Row, p *qstats.Pred) float64 {
	if len(rows) == 0 {
		return 0
	}
	hit := 0
	for _, row := range rows {
		if rowMatches(row, p) {
			hit++
		}
	}
	return float64(hit) / float64(len(rows))
}

func rowMatches(row qstats.Row, p *qstats.Pred) bool {
	switch p.Kind {
	case qstats.PredAtom:
		return atomMatches(row, p.Atom)
	case qstats.PredNot:
		return !rowMatches(row, p.Args[0])
	case qstats.PredAnd:
		for _, ch := range p.Args {
			if !rowMatches(row, ch) {
				return false
			}
		}
		return true
	case qstats.PredOr:
		for _, ch := range p.Args {
			if rowMatches(row, ch) {
				return true
			}
		}
		return false
	}
	return false
}

func atomMatches(row qstats.Row, a *qstats.Atom) bool {
	v := row[a.Column]
	switch a.Op {
	case qstats.OpIsNull:
		return v == nil
	case qstats.OpIsNotNull:
		return v != nil
	case qstats.OpEq:
		return valuesEq(v, a.Value)
	case qstats.OpNe:
		return v != nil && !valuesEq(v, a.Value)
	case qstats.OpLt:
		return v != nil && compareAny(v, a.Value) < 0
	case qstats.OpLe:
		return v != nil && compareAny(v, a.Value) <= 0
	case qstats.OpGt:
		return v != nil && compareAny(v, a.Value) > 0
	case qstats.OpGe:
		return v != nil && compareAny(v, a.Value) >= 0
	case qstats.OpBetween:
		return v != nil && compareAny(v, a.Lo) >= 0 && compareAny(v, a.Hi) <= 0
	case qstats.OpIn:
		for _, x := range a.Values {
			if valuesEq(v, x) {
				return true
			}
		}
		return false
	case qstats.OpNotDistinctFrom:
		if a.Value == nil {
			return v == nil
		}
		return v != nil && valuesEq(v, a.Value)
	case qstats.OpDistinctFrom:
		if a.Value == nil {
			return v != nil
		}
		return v == nil || !valuesEq(v, a.Value)
	}
	return false
}

func valuesEq(a, b any) bool {
	if a == nil || b == nil {
		return a == nil && b == nil
	}
	af, aok := toFloat(a)
	bf, bok := toFloat(b)
	if aok && bok {
		return af == bf
	}
	return fmt.Sprint(a) == fmt.Sprint(b)
}

func compareAny(a, b any) int {
	af, aok := toFloat(a)
	bf, bok := toFloat(b)
	if aok && bok {
		switch {
		case af < bf:
			return -1
		case af > bf:
			return 1
		default:
			return 0
		}
	}
	as, _ := a.(string)
	bs, _ := b.(string)
	if as < bs {
		return -1
	}
	if as > bs {
		return 1
	}
	return 0
}

func toFloat(v any) (float64, bool) {
	switch x := v.(type) {
	case int:
		return float64(x), true
	case int64:
		return float64(x), true
	case float64:
		return x, true
	case float32:
		return float64(x), true
	}
	return 0, false
}

func evaluate(rows []qstats.Row, preds []struct {
	name string
	p    *qstats.Pred
}) []caseResult {
	cat, err := qstats.BuildCatalog(rows, qstats.Config{JointMCVSize: 512, HistBuckets: 40, MCVSize: 128})
	if err != nil {
		panic(err)
	}
	out := make([]caseResult, 0, len(preds))
	for _, pc := range preds {
		trueSel := trueSelectivity(rows, pc.p)
		corrSel, err := cat.Selectivity(pc.p)
		if err != nil {
			panic(err)
		}
		indep := naiveIndependence(cat, pc.p)
		out = append(out, caseResult{name: pc.name, pred: pc.p, trueSel: trueSel, indepSel: indep, corrSel: corrSel})
	}
	return out
}

// naiveIndependence approximates the old optimizer: product of marginal
// selectivities of the atom leaves (no joint correction).
func naiveIndependence(cat *qstats.Catalog, p *qstats.Pred) float64 {
	switch p.Kind {
	case qstats.PredAtom:
		if p.Atom.Op == qstats.OpColNotDistinct || p.Atom.Op == qstats.OpColDistinct {
			s, _ := cat.Selectivity(p)
			return s
		}
		cs, ok := cat.Column(p.Atom.Column)
		if !ok {
			return 1
		}
		return cs.SelectivityAtom(p.Atom)
	case qstats.PredAnd:
		s := 1.0
		for _, ch := range p.Args {
			s *= naiveIndependence(cat, ch)
		}
		return s
	case qstats.PredOr:
		comp := 1.0
		for _, ch := range p.Args {
			comp *= 1 - naiveIndependence(cat, ch)
		}
		return 1 - comp
	case qstats.PredNot:
		return 1 - naiveIndependence(cat, p.Args[0])
	}
	return 1
}

func printReport(title string, rs []caseResult) {
	fmt.Printf("\n=== %s ===\n", title)
	fmt.Printf("%-34s %8s %8s %8s | %7s %7s\n", "predicate", "true", "indep", "corrected", "errInd", "errCorr")
	for _, r := range rs {
		errInd := abs(r.indepSel - r.trueSel)
		errCorr := abs(r.corrSel - r.trueSel)
		fmt.Printf("%-34s %8.4f %8.4f %8.4f | %7.4f %7.4f\n", r.name, r.trueSel, r.indepSel, r.corrSel, errInd, errCorr)
	}
}

func abs(x float64) float64 {
	if x < 0 {
		return -x
	}
	return x
}

func printSkewReport(rows []qstats.Row) {
	preds := []struct {
		name string
		p    *qstats.Pred
	}{
		{"uid = 0 (hot)", qstats.Eq("uid", 0)},
		{"uid = 1", qstats.Eq("uid", 1)},
		{"uid = 500 (tail)", qstats.Eq("uid", 500)},
		{"uid < 10", qstats.Lt("uid", 10)},
		{"uid <= 100", qstats.Le("uid", 100)},
		{"uid BETWEEN 100 AND 400", qstats.Between("uid", 100, 400)},
		{"uid > 1500", qstats.Gt("uid", 1500)},
		{"uid IN (0,1,2,3)", qstats.In("uid", 0, 1, 2, 3)},
		{"channel = web", qstats.Eq("channel", "web")},
		{"channel IN (web,app)", qstats.In("channel", "web", "app")},
		{"amount BETWEEN 400 AND 600", qstats.Between("amount", 400.0, 600.0)},
		{"uid<50 AND channel=web", qstats.And(qstats.Lt("uid", 50), qstats.Eq("channel", "web"))},
		{"uid=0 OR uid=1", qstats.Or(qstats.Eq("uid", 0), qstats.Eq("uid", 1))},
	}
	printReport("Skewed distribution (200k rows)", evaluate(rows, preds))
}

func printCorrReport(rows []qstats.Row) {
	cat, _ := qstats.BuildCatalog(rows, qstats.Config{JointMCVSize: 512, HistBuckets: 40, MCVSize: 128})
	for _, g := range [][]string{{"province", "city"}, {"brand", "model"}} {
		j, ok := cat.Joint(g...)
		if ok {
			fc, _ := j.FDDegree(g[1], g[0])
			fr, _ := j.FDDegree(g[0], g[1])
			fmt.Printf("FD %s -> %s = %.4f ; %s -> %s = %.4f ; joint NDV=%d MCV mass=%.3f\n",
				g[1], g[0], fc, g[0], g[1], fr, j.NDV, float64(j.MCV.Mass)/float64(j.N))
		}
	}
	preds := []predCase{
		{"province=广东", qstats.Eq("province", "广东")},
		{"city=广州", qstats.Eq("city", "广州")},
		{"广东 AND 广州 (valid)", qstats.And(qstats.Eq("province", "广东"), qstats.Eq("city", "广州"))},
		{"广东 AND 深圳 (valid)", qstats.And(qstats.Eq("province", "广东"), qstats.Eq("city", "深圳"))},
		{"广东 AND 北京 (impossible)", qstats.And(qstats.Eq("province", "广东"), qstats.Eq("city", "北京"))},
		{"江苏 AND 杭州 (impossible)", qstats.And(qstats.Eq("province", "江苏"), qstats.Eq("city", "杭州"))},
		{"华为 AND Mate60 (valid)", qstats.And(qstats.Eq("brand", "华为"), qstats.Eq("model", "Mate60"))},
		{"苹果 AND 汉EV (impossible)", qstats.And(qstats.Eq("brand", "苹果"), qstats.Eq("model", "汉EV"))},
		{"广东 OR 浙江", qstats.Or(qstats.Eq("province", "广东"), qstats.Eq("province", "浙江"))},
		{"(广东,广州) OR (浙江,杭州)", qstats.Or(
			qstats.And(qstats.Eq("province", "广东"), qstats.Eq("city", "广州")),
			qstats.And(qstats.Eq("province", "浙江"), qstats.Eq("city", "杭州")))},
		{"city IN (广州,深圳,杭州)", qstats.In("city", "广州", "深圳", "杭州")},
		{"province IS NOT DISTINCT FROM 广东", qstats.NotDistinctFrom("province", "广东")},
	}
	printReport("Strong correlation province/city + brand/model (120k)", evaluateWith(rows, cat, preds))
}

func printNullReport(rows []qstats.Row) {
	preds := []struct {
		name string
		p    *qstats.Pred
	}{
		{"a IS NULL", qstats.IsNull("a")},
		{"a IS NOT NULL", qstats.IsNotNull("a")},
		{"a = 1", qstats.Eq("a", 1)},
		{"a IS NOT DISTINCT FROM NULL", qstats.NotDistinctFrom("a", nil)},
		{"a IS NOT DISTINCT FROM 1", qstats.NotDistinctFrom("a", 1)},
		{"a IS DISTINCT FROM 1", qstats.DistinctFrom("a", 1)},
		{"a IS NULL AND b IS NULL", qstats.And(qstats.IsNull("a"), qstats.IsNull("b"))},
		{"a = 1 OR b = 2", qstats.Or(qstats.Eq("a", 1), qstats.Eq("b", 2))},
		{"a IS NULL AND a = 1 (contradiction)", qstats.And(qstats.IsNull("a"), qstats.Eq("a", 1))},
	}
	printReport("All-NULL boundary (50k)", evaluate(rows, preds))
}

type predCase struct {
	name string
	p    *qstats.Pred
}

func evaluateWith(rows []qstats.Row, cat *qstats.Catalog, preds []predCase) []caseResult {
	out := make([]caseResult, 0, len(preds))
	for _, pc := range preds {
		trueSel := scanMatch(rows, pc.p)
		corrSel, err := cat.Selectivity(pc.p)
		if err != nil {
			panic(err)
		}
		out = append(out, caseResult{name: pc.name, pred: pc.p, trueSel: trueSel, indepSel: naiveIndependence(cat, pc.p), corrSel: corrSel})
	}
	return out
}
