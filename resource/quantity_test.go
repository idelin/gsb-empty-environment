package resource

import "testing"

func TestParseQuantity(t *testing.T) {
	cases := []struct {
		in   string
		want string
	}{
		{"0", "0"},
		{"1", "1"},
		{"1.5", "1.5"},
		{"100m", "0.1"},
		{"1500m", "1.5"},
		{"1k", "1000"},
		{"1Ki", "1024"},
		{"1Gi", "1073741824"},
		{"2Mi", "2097152"},
		{"1e3", "1000"},
		{"1.5e2", "150"},
		{"500u", "0.0005"},
		{"1000M", "1000000000"},
		{" 2 ", "2"},
	}
	for _, tc := range cases {
		got, err := ParseQuantity(tc.in)
		if err != nil {
			t.Fatalf("ParseQuantity(%q) error: %v", tc.in, err)
		}
		if got.String() != tc.want {
			t.Errorf("ParseQuantity(%q) = %s, want %s", tc.in, got.String(), tc.want)
		}
	}
}

func TestParseQuantityEquality(t *testing.T) {
	a := MustParse("1Gi")
	b := MustParse("1073741824")
	if !a.Equal(b) {
		t.Fatalf("1Gi should equal 1073741824, got %s vs %s", a, b)
	}
	milli := MustParse("1000m")
	one := MustParse("1")
	if !milli.Equal(one) {
		t.Fatalf("1000m should equal 1")
	}
	if MustParse("500m").Cmp(MustParse("1")) >= 0 {
		t.Fatalf("500m must be smaller than 1")
	}
}

func TestParseQuantityErrors(t *testing.T) {
	for _, in := range []string{"", "abc", "1Xi", "1.2.3", "-1", "-500m", "-1e2"} {
		if _, err := ParseQuantity(in); err == nil {
			t.Errorf("ParseQuantity(%q) expected error", in)
		}
	}
}

func TestQuantityArithmetic(t *testing.T) {
	sum := MustParse("100m").Add(MustParse("200m"))
	if !sum.Equal(MustParse("300m")) {
		t.Fatalf("sum = %s", sum)
	}
	max := MustParse("2").Max(MustParse("1500m"))
	if !max.Equal(MustParse("2")) {
		t.Fatalf("max = %s", max)
	}
	diff := MustParse("1Gi").Sub(MustParse("1024Mi"))
	if !diff.IsZero() {
		t.Fatalf("1Gi - 1024Mi = %s, want 0", diff)
	}
}
