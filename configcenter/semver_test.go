package configcenter

import "testing"

func TestParseSemVerAndCompare(t *testing.T) {
	cases := []struct {
		a, b string
		want int // Compare(a,b)
	}{
		{"1.0.0", "1.0.0", 0},
		{"1.0.1", "1.0.0", 1},
		{"1.1.0", "1.0.99", 1},
		{"2.0.0", "1.99.99", 1},
		{"v1.2.3", "1.2.3", 0},
		{"1.0.0-rc.1", "1.0.0", -1}, // 预发布低于正式版
		{"1.0.0-alpha", "1.0.0-alpha.1", -1},
		{"1.0.0-alpha.1", "1.0.0-alpha.beta", -1}, // 数字标识低于字母
		{"1.0.0-alpha.beta", "1.0.0-beta", -1},
		{"1.0.0-beta", "1.0.0-rc.1", -1},
		{"1.0.0-rc.1", "1.0.0", -1},
		{"1.2.0", "1.2", 0}, // 省略段补零
	}
	for _, tc := range cases {
		va, err := ParseSemVer(tc.a)
		if err != nil {
			t.Fatalf("ParseSemVer(%q): %v", tc.a, err)
		}
		vb, err := ParseSemVer(tc.b)
		if err != nil {
			t.Fatalf("ParseSemVer(%q): %v", tc.b, err)
		}
		if got := va.Compare(vb); got != tc.want {
			t.Errorf("Compare(%q,%q)=%d, want %d", tc.a, tc.b, got, tc.want)
		}
	}

	if _, err := ParseSemVer("not-a-version"); err == nil {
		t.Fatal("非法版本应返回错误")
	}
}

func TestRangeBoundaries(t *testing.T) {
	cases := []struct {
		expr    string
		version string
		want    bool
	}{
		// >= 边界包含下界
		{">=1.0.0", "1.0.0", true},
		{">=1.0.0", "1.0.1", true},
		{">=1.0.0", "2.0.0", true},
		{">=1.0.0", "0.9.9", false},
		{">=1.0.0", "1.0.0-rc.1", false},
		// < 边界严格排除
		{"<1.0.0", "0.9.9", true},
		{"<1.0.0", "1.0.0", false},
		{"<=1.0.0", "1.0.0", true},
		{">1.0.0", "1.0.0", false},
		{"=1.2.3", "1.2.3", true},
		{"=1.2.3", "1.2.4", false},
		{"!=1.2.3", "1.2.4", true},
		{"!=1.2.3", "1.2.3", false},
		// 复合 AND 区间
		{">=1.0.0,<2.0.0", "1.9.9", true},
		{">=1.0.0,<2.0.0", "2.0.0", false},
		{">=1.0.0,<2.0.0", "0.9.9", false},
		// 脱字符 caret 边界
		{"^1.2.3", "1.2.3", true},
		{"^1.2.3", "1.2.99", true},
		{"^1.2.3", "1.3.0", true}, // major 锁定为 1，minor 可升级
		{"^1.2.3", "1.9.9", true},
		{"^1.2.3", "2.0.0", false},
		{"^0.2.3", "0.2.9", true},
		{"^0.2.3", "0.3.0", false},
		{"^0.0.3", "0.0.3", true},
		{"^0.0.3", "0.0.4", false},
		// 波浪号 tilde 边界
		{"~1.2.3", "1.2.3", true},
		{"~1.2.3", "1.2.9", true},
		{"~1.2.3", "1.3.0", false},
		{"~1.2", "1.2.9", true},
		{"~1.2", "1.3.0", false},
		{"~1", "1.9.9", true},
		{"~1", "2.0.0", false},
		// 通配
		{"1.x", "1.0.0", true},
		{"1.x", "1.9.9", true},
		{"1.x", "2.0.0", false},
		{"1.2.*", "1.2.0", true},
		{"1.2.*", "1.2.9", true},
		{"1.2.*", "1.3.0", false},
		{"*", "9.9.9", true},
	}
	for _, tc := range cases {
		got, err := MatchVersionRange(tc.expr, tc.version)
		if err != nil {
			t.Errorf("MatchVersionRange(%q,%q) 意外错误: %v", tc.expr, tc.version, err)
			continue
		}
		if got != tc.want {
			t.Errorf("MatchVersionRange(%q,%q)=%v, want %v", tc.expr, tc.version, got, tc.want)
		}
	}

	if _, err := ParseRange(">=not-version"); err == nil {
		t.Fatal("非法范围应报错")
	}
}

func TestSemVerPredicateBoundaryIntegration(t *testing.T) {
	rule := Rule{
		ID:       "v2-plus",
		Enabled:  true,
		Priority: 1,
		Match:    []Predicate{{Key: "version", Op: OpSemVer, Value: ">=2.0.0"}},
		BranchID: "b",
	}
	boundary := Instance{AppID: "app", InstanceID: "i-bound", Version: "2.0.0"}
	below := Instance{AppID: "app", InstanceID: "i-old", Version: "1.9.9"}
	if !rule.Matches(boundary) {
		t.Error("语义版本边界 2.0.0 必须命中 >=2.0.0")
	}
	if rule.Matches(below) {
		t.Error("1.9.9 不应命中 >=2.0.0")
	}

	upper := Rule{ID: "v1-only", Enabled: true, Match: []Predicate{{Key: "version", Op: OpSemVer, Value: "<2.0.0"}}}
	if !upper.Matches(Instance{Version: "1.9.9"}) {
		t.Error("1.9.9 应命中 <2.0.0")
	}
	if upper.Matches(Instance{Version: "2.0.0"}) {
		t.Error("2.0.0 不应命中严格 <2.0.0")
	}
}
