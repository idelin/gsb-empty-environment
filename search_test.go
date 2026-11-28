package ldapguard

import (
	"errors"
	"testing"
)

func parseSearch(t *testing.T, data []byte) *SearchRequest {
	t.Helper()
	msg, err := ParseMessage(data)
	if err != nil {
		t.Fatalf("ParseMessage: %v", err)
	}
	sr, ok := msg.Op.(*SearchRequest)
	if !ok {
		t.Fatalf("Op type = %T, want *SearchRequest", msg.Op)
	}
	return sr
}

func TestParseValidSearchRequest(t *testing.T) {
	filter := andFilter(
		equalityFilter("objectClass", "person"),
		notFilter(presentFilter("userAccountControl")),
	)
	sr := parseSearch(t, buildSearchMessage("ou=people,dc=example,dc=com", filter, "cn", "mail"))
	if sr.BaseObject != "ou=people,dc=example,dc=com" {
		t.Fatalf("BaseObject = %q", sr.BaseObject)
	}
	if sr.Scope != ScopeWholeSubtree {
		t.Fatalf("Scope = %d, want wholeSubtree", sr.Scope)
	}
	if len(sr.Attributes) != 2 || sr.Attributes[0] != "cn" || sr.Attributes[1] != "mail" {
		t.Fatalf("Attributes = %v", sr.Attributes)
	}
	and, ok := sr.Filter.(*FilterAnd)
	if !ok {
		t.Fatalf("Filter type = %T, want *FilterAnd", sr.Filter)
	}
	if len(and.Children) != 2 {
		t.Fatalf("and children = %d, want 2", len(and.Children))
	}
	eq, ok := and.Children[0].(*FilterEqualityMatch)
	if !ok || eq.Attribute != "objectClass" || string(eq.Value) != "person" {
		t.Fatalf("unexpected equality node: %#v", and.Children[0])
	}
	not, ok := and.Children[1].(*FilterNot)
	if !ok {
		t.Fatalf("child type = %T, want *FilterNot", and.Children[1])
	}
	if _, ok := not.Child.(*FilterPresent); !ok {
		t.Fatalf("not child type = %T, want *FilterPresent", not.Child)
	}
}

func TestParseAllFilterKinds(t *testing.T) {
	substrings := encCtx(4, true, concat(
		encOctet("cn"),
		encSeq(
			encCtx(SubInitial, false, []byte("al")),
			encCtx(SubAny, false, []byte("ic")),
			encCtx(SubFinal, false, []byte("e")),
		),
	))
	extensible := encCtx(9, true, concat(
		encCtx(1, false, []byte("caseIgnoreMatch")),
		encCtx(2, false, []byte("cn")),
		encCtx(3, false, []byte("alice")),
		encCtx(4, false, []byte{0xff}),
	))
	filter := orFilter(
		encCtx(5, true, concat(encOctet("uidNumber"), encOctet("1000"))),
		encCtx(6, true, concat(encOctet("uidNumber"), encOctet("2000"))),
		encCtx(8, true, concat(encOctet("cn"), encOctet("alice"))),
		substrings,
		extensible,
	)
	sr := parseSearch(t, buildSearchMessage("dc=example,dc=com", filter))
	or, ok := sr.Filter.(*FilterOr)
	if !ok || len(or.Children) != 5 {
		t.Fatalf("unexpected or filter: %#v", sr.Filter)
	}
	if _, ok := or.Children[0].(*FilterGreaterOrEqual); !ok {
		t.Fatalf("child 0 = %T", or.Children[0])
	}
	if _, ok := or.Children[1].(*FilterLessOrEqual); !ok {
		t.Fatalf("child 1 = %T", or.Children[1])
	}
	if _, ok := or.Children[2].(*FilterApproxMatch); !ok {
		t.Fatalf("child 2 = %T", or.Children[2])
	}
	sub, ok := or.Children[3].(*FilterSubstrings)
	if !ok || sub.Attribute != "cn" || len(sub.Parts) != 3 {
		t.Fatalf("unexpected substrings: %#v", or.Children[3])
	}
	if sub.Parts[0].Kind != SubInitial || string(sub.Parts[0].Value) != "al" {
		t.Fatalf("unexpected initial part: %#v", sub.Parts[0])
	}
	ext, ok := or.Children[4].(*FilterExtensibleMatch)
	if !ok {
		t.Fatalf("child 4 = %T", or.Children[4])
	}
	if ext.MatchingRule != "caseIgnoreMatch" || ext.Attribute != "cn" ||
		string(ext.Value) != "alice" || !ext.DNAttributes {
		t.Fatalf("unexpected extensibleMatch: %+v", ext)
	}
}

func TestRejectEmptyAndOrFilter(t *testing.T) {
	for name, filter := range map[string][]byte{
		"empty and": andFilter(),
		"empty or":  orFilter(),
	} {
		t.Run(name, func(t *testing.T) {
			data := buildSearchMessage("dc=example,dc=com", filter)
			if _, err := ParseMessage(data); !errors.Is(err, ErrEmptyFilterSet) {
				t.Fatalf("err = %v, want ErrEmptyFilterSet", err)
			}
		})
	}
}

func TestRejectFilterAttributeInjection(t *testing.T) {
	// Attribute name containing filter metacharacters.
	data := buildSearchMessage("dc=example,dc=com", presentFilter("cn)(objectClass="))
	if _, err := ParseMessage(data); !errors.Is(err, ErrInvalidAttribute) {
		t.Fatalf("err = %v, want ErrInvalidAttribute", err)
	}
}

func TestRejectInvalidRequestedAttribute(t *testing.T) {
	data := buildSearchMessage("dc=example,dc=com", presentFilter("objectClass"), "cn;bad option")
	if _, err := ParseMessage(data); !errors.Is(err, ErrInvalidAttribute) {
		t.Fatalf("err = %v, want ErrInvalidAttribute", err)
	}
}

func TestRejectInvalidScope(t *testing.T) {
	inner := concat(
		encInt(2),
		encApp(3,
			encOctet("dc=example,dc=com"),
			encEnum(7), // invalid scope
			encEnum(0), encInt(0), encInt(0), encBool(false),
			presentFilter("objectClass"),
			encSeq(),
		),
	)
	if _, err := ParseMessage(encSeq(inner)); !errors.Is(err, ErrMalformed) {
		t.Fatalf("err = %v, want ErrMalformed", err)
	}
}

func TestNumericOIDAttributeAccepted(t *testing.T) {
	data := buildSearchMessage("dc=example,dc=com", equalityFilter("2.5.4.3", "alice"))
	sr := parseSearch(t, data)
	eq, ok := sr.Filter.(*FilterEqualityMatch)
	if !ok || eq.Attribute != "2.5.4.3" {
		t.Fatalf("unexpected filter: %#v", sr.Filter)
	}
}
