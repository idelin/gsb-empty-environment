package qstats_test

import (
	"fmt"
	"math"
	"math/rand"
	"testing"

	"prescreen.local/ps-0fd6a74862/qstats"
)

// ---- deterministic fixtures ---------------------------------------------

// skewRows produces a strongly skewed integer key (small ids are hot), a
// Gaussian-ish float amount and a skewed categorical channel.
func skewRows(n int) []qstats.Row {
	rng := rand.New(rand.NewSource(42))
	channels := []string{"web", "app", "store", "partner", "other"}
	weights := []float64{0.45, 0.30, 0.15, 0.07, 0.03}
	rows := make([]qstats.Row, n)
	for i := range rows {
		uid := int(math.Pow(rng.Float64(), 2.4) * 2000)
		amount := math.Round(rng.NormFloat64()*100 + 500)
		ch := weightedIndex(rng, weights)
		rows[i] = qstats.Row{"uid": uid, "amount": amount, "channel": channels[ch]}
	}
	return rows
}

var fixtureProvinceCities = map[string][]string{
	"广东": {"广州", "深圳", "东莞", "佛山", "珠海"},
	"浙江": {"杭州", "宁波", "温州", "嘉兴"},
	"江苏": {"南京", "苏州", "无锡", "常州", "南通"},
	"四川": {"成都", "绵阳", "德阳"},
	"湖北": {"武汉", "宜昌", "襄阳"},
	"陕西": {"西安", "咸阳", "宝鸡"},
}

var fixtureProvinceWeight = map[string]float64{
	"广东": 0.30, "江苏": 0.22, "浙江": 0.18, "四川": 0.12, "湖北": 0.10, "陕西": 0.08,
}

var fixtureBrandModels = map[string][]string{
	"华为":  {"Mate60", "Pura70", "Nova12"},
	"小米":  {"Xiaomi14", "RedmiK70", "Civi4"},
	"苹果":  {"iPhone15", "iPhone15Pro", "iPhone16"},
	"比亚迪": {"汉EV", "秦PLUS", "宋PLUS"},
}

var fixtureBrandWeight = map[string]float64{
	"华为": 0.28, "小米": 0.26, "苹果": 0.24, "比亚迪": 0.22,
}

// correlatedRows is the strong-correlation fixture: city functionally
// determines province and model determines brand.
func correlatedRows(n int) []qstats.Row {
	rng := rand.New(rand.NewSource(7))
	provinces := sortedStringKeys(fixtureProvinceWeight)
	brands := sortedStringKeys(fixtureBrandWeight)
	rows := make([]qstats.Row, n)
	for i := range rows {
		prov := provinces[weightedIndex(rng, weightedSlice(provinces, fixtureProvinceWeight))]
		cities := fixtureProvinceCities[prov]
		city := cities[weightedIndex(rng, uniformWeights(len(cities)))]
		brand := brands[weightedIndex(rng, weightedSlice(brands, fixtureBrandWeight))]
		models := fixtureBrandModels[brand]
		model := models[weightedIndex(rng, uniformWeights(len(models)))]
		rows[i] = qstats.Row{
			"province": prov, "city": city,
			"brand": brand, "model": model,
		}
	}
	return rows
}

// numericCorrelatedRows gives a numeric strongly-correlated pair: cid is a
// city id whose hundreds digit is the province id (cid -> pid FD=1).
func numericCorrelatedRows(n int) []qstats.Row {
	rng := rand.New(rand.NewSource(31))
	rows := make([]qstats.Row, n)
	for i := range rows {
		pid := weightedIndex(rng, descendingWeights(30))
		nc := 4 + (pid*7)%9
		cityIdx := rng.Intn(nc)
		cid := pid*100 + cityIdx
		rows[i] = qstats.Row{"pid": pid, "cid": cid}
	}
	return rows
}

func allNullRows(n int) []qstats.Row {
	rows := make([]qstats.Row, n)
	for i := range rows {
		rows[i] = qstats.Row{"a": nil, "b": nil}
	}
	return rows
}

// tailUniformRows: one hot MCV value 0 plus uniformly repeated tail values
// 1..100, giving a clean post-MCV equi-depth histogram.
func tailUniformRows() []qstats.Row {
	var rows []qstats.Row
	for i := 0; i < 4000; i++ {
		rows = append(rows, qstats.Row{"k": 0})
	}
	for v := 1; v <= 100; v++ {
		for i := 0; i < 60; i++ {
			rows = append(rows, qstats.Row{"k": v})
		}
	}
	return rows
}

// ---- brute-force truth ---------------------------------------------------

// trueSelectivity evaluates p by scanning every row (test oracle).
func trueSelectivity(rows []qstats.Row, p *qstats.Pred) float64 {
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
		return valuesEqualTest(v, a.Value)
	case qstats.OpNe:
		return v != nil && !valuesEqualTest(v, a.Value)
	case qstats.OpLt:
		return v != nil && compareTest(v, a.Value) < 0
	case qstats.OpLe:
		return v != nil && compareTest(v, a.Value) <= 0
	case qstats.OpGt:
		return v != nil && compareTest(v, a.Value) > 0
	case qstats.OpGe:
		return v != nil && compareTest(v, a.Value) >= 0
	case qstats.OpBetween:
		return v != nil && compareTest(v, a.Lo) >= 0 && compareTest(v, a.Hi) <= 0
	case qstats.OpIn:
		for _, x := range a.Values {
			if valuesEqualTest(v, x) {
				return true
			}
		}
		return false
	case qstats.OpNotDistinctFrom:
		if a.Value == nil {
			return v == nil
		}
		return v != nil && valuesEqualTest(v, a.Value)
	case qstats.OpDistinctFrom:
		if a.Value == nil {
			return v != nil
		}
		return v == nil || !valuesEqualTest(v, a.Value)
	case qstats.OpColNotDistinct:
		return valuesEqualTest(row[a.Column], row[a.Column2])
	case qstats.OpColDistinct:
		return !valuesEqualTest(row[a.Column], row[a.Column2])
	}
	return false
}

func valuesEqualTest(a, b any) bool {
	if a == nil || b == nil {
		return a == nil && b == nil
	}
	af, aok := asFloat(a)
	bf, bok := asFloat(b)
	if aok && bok {
		return af == bf
	}
	return fmt.Sprint(a) == fmt.Sprint(b)
}

func compareTest(a, b any) int {
	af, aok := asFloat(a)
	bf, bok := asFloat(b)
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

func asFloat(v any) (float64, bool) {
	switch x := v.(type) {
	case int:
		return float64(x), true
	case int8:
		return float64(x), true
	case int16:
		return float64(x), true
	case int32:
		return float64(x), true
	case int64:
		return float64(x), true
	case uint:
		return float64(x), true
	case uint64:
		return float64(x), true
	case float32:
		return float64(x), true
	case float64:
		return x, true
	}
	return 0, false
}

// ---- small helpers -------------------------------------------------------

func weightedIndex(rng *rand.Rand, weights []float64) int {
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

func descendingWeights(n int) []float64 {
	w := make([]float64, n)
	for i := range w {
		w[i] = 1.0 / float64(i+1)
	}
	return w
}

func weightedSlice(keys []string, m map[string]float64) []float64 {
	w := make([]float64, len(keys))
	for i, k := range keys {
		w[i] = m[k]
	}
	return w
}

func sortedStringKeys(m map[string]float64) []string {
	keys := make([]string, 0, len(m))
	for k := range m {
		keys = append(keys, k)
	}
	for i := 0; i < len(keys); i++ {
		for j := i + 1; j < len(keys); j++ {
			if keys[j] < keys[i] {
				keys[i], keys[j] = keys[j], keys[i]
			}
		}
	}
	return keys
}

func approxEqual(a, b, tol float64) bool {
	d := a - b
	if d < 0 {
		d = -d
	}
	return d <= tol
}

func mustEstimate(t *testing.T, cat *qstats.Catalog, p *qstats.Pred) float64 {
	t.Helper()
	s, err := cat.Selectivity(p)
	if err != nil {
		t.Fatalf("Selectivity(%s): %v", p.String(), err)
	}
	return s
}
