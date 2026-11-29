package jetstream

import "testing"

func TestSubjectMatches(t *testing.T) {
	t.Parallel()
	tests := []struct {
		filter  string
		subject string
		want    bool
	}{
		{"orders.created", "orders.created", true},
		{"orders.created", "orders.updated", false},
		{"orders.*", "orders.created", true},
		{"orders.*", "orders.created.eu", false},
		{"orders.>", "orders.created", true},
		{"orders.>", "orders.created.eu", true},
		{"orders.>", "orders", false},
		{">", "anything", true},
		{"*.created", "orders.created", true},
		{"*.created", "orders.eu.created", false},
	}
	for _, test := range tests {
		if got := SubjectMatches(test.filter, test.subject); got != test.want {
			t.Errorf("SubjectMatches(%q, %q) = %v, want %v", test.filter, test.subject, got, test.want)
		}
	}
}

func TestSubjectValidation(t *testing.T) {
	t.Parallel()
	for _, subject := range []string{"", ".", "foo.", ".foo", "foo.*", "foo.>"} {
		if IsValidSubject(subject) {
			t.Errorf("IsValidSubject(%q) = true", subject)
		}
	}
	for _, filter := range []string{"", "foo..bar", "foo.>.bar", "foo.>.*"} {
		if IsValidSubjectFilter(filter) {
			t.Errorf("IsValidSubjectFilter(%q) = true", filter)
		}
	}
	if !IsValidSubjectFilter("foo.*.>") {
		t.Error("IsValidSubjectFilter rejected a valid trailing > filter")
	}
}
