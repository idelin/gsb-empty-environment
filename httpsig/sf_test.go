package httpsig_test

import (
	"errors"
	"strings"
	"testing"

	"formal.local/w06-a2be63ada3/httpsig"
)

func TestParseDictionarySignatureInputEscapes(t *testing.T) {
	field := `sig1=("@method" "@query-param";name="q\"x\\y" "x-esc";k="a\"b");created=1700000000;expires=1700000300;keyid="k\"id";alg="hmac-sha256";nonce="n\\z";req=?1`

	dict, err := httpsig.ParseDictionary(field)
	if err != nil {
		t.Fatalf("ParseDictionary: %v", err)
	}
	member, ok := dict.Get("sig1")
	if !ok || member.Inner == nil {
		t.Fatalf("sig1 inner list missing: %+v", member)
	}
	if got := len(member.Inner.Items); got != 3 {
		t.Fatalf("expected 3 covered items, got %d", got)
	}
	if name := member.Inner.Items[0].Value; name != "@method" {
		t.Fatalf("first component = %v", name)
	}
	qp := member.Inner.Items[1]
	if qp.Value != "@query-param" {
		t.Fatalf("second component = %v", qp.Value)
	}
	paramName, ok := httpsig.ParamString(qp.Params, "name")
	if !ok || paramName != `q"x\y` {
		t.Fatalf("escaped name param = %q (ok=%v)", paramName, ok)
	}
	escaped, _ := httpsig.ParamString(member.Inner.Items[2].Params, "k")
	if escaped != `a"b` {
		t.Fatalf("escaped k param = %q", escaped)
	}

	params := member.Inner.Params
	if created, ok := httpsig.ParamInt64(params, "created"); !ok || created != 1700000000 {
		t.Fatalf("created = %d ok=%v", created, ok)
	}
	if expires, _ := httpsig.ParamInt64(params, "expires"); expires != 1700000300 {
		t.Fatalf("expires = %d", expires)
	}
	if keyID, _ := httpsig.ParamString(params, "keyid"); keyID != `k"id` {
		t.Fatalf("keyid unescaped = %q", keyID)
	}
	if alg, _ := httpsig.ParamString(params, "alg"); alg != "hmac-sha256" {
		t.Fatalf("alg = %q", alg)
	}
	if nonce, _ := httpsig.ParamString(params, "nonce"); nonce != `n\z` {
		t.Fatalf("nonce unescaped = %q", nonce)
	}
	if req, ok := httpsig.ParamBool(params, "req"); !ok || !req {
		t.Fatalf("req boolean = %v ok=%v", req, ok)
	}
}

func TestParseSignatureByteSequence(t *testing.T) {
	dict, err := httpsig.ParseDictionary(`sig1=:aGVsbG8td29ybGQ=:, sig2=:c2lnbmF0dXJl:`)
	if err != nil {
		t.Fatalf("ParseDictionary: %v", err)
	}
	member, ok := dict.Get("sig1")
	if !ok || member.Item == nil {
		t.Fatal("sig1 item missing")
	}
	signature, ok := member.Item.Value.([]byte)
	if !ok {
		t.Fatalf("sig1 value type %T", member.Item.Value)
	}
	if string(signature) != "hello-world" {
		t.Fatalf("decoded signature = %q", signature)
	}
	member2, _ := dict.Get("sig2")
	sig2, _ := member2.Item.Value.([]byte)
	if string(sig2) != "signature" {
		t.Fatalf("sig2 = %q", sig2)
	}
}

func TestParseDictionaryErrors(t *testing.T) {
	bad := []string{
		`sig1="a\q"`,          // invalid string escape
		`sig1=("@method"`,     // unterminated inner list
		`sig1="abc" trailing`, // garbage after member
		`a=1, a=2`,            // duplicate dictionary key
		`sig1=("@method"),`,   // trailing comma
		`sig1=?x`,             // invalid boolean
		`sig1=:not base64!:`,  // invalid byte sequence alphabet
	}
	for _, field := range bad {
		if _, err := httpsig.ParseDictionary(field); err == nil {
			t.Errorf("expected parse error for %q", field)
		}
	}
}

func TestStructuredFieldCanonicalSerialization(t *testing.T) {
	field := "sig1=(  \"@method\"   \"@path\";req );created=1;keyid=\"k\";alg=\"hmac-sha256\";flag=?0"
	dict, err := httpsig.ParseDictionary(field)
	if err != nil {
		t.Fatalf("ParseDictionary: %v", err)
	}
	member, _ := dict.Get("sig1")
	canonical, err := httpsig.SerializeInnerList(*member.Inner)
	if err != nil {
		t.Fatalf("SerializeInnerList: %v", err)
	}
	want := `("@method" "@path";req);created=1;keyid="k";alg="hmac-sha256";flag=?0`
	if canonical != want {
		t.Fatalf("canonical serialization\nwant %s\ngot  %s", want, canonical)
	}

	if got := httpsig.SerializeSFString(`a"b\c`); got != `"a\"b\\c"` {
		t.Fatalf("SerializeSFString = %q", got)
	}
}

func TestParseEmptyDictionary(t *testing.T) {
	dict, err := httpsig.ParseDictionary("   ")
	if err != nil {
		t.Fatal(err)
	}
	if len(dict.Members) != 0 {
		t.Fatalf("expected empty dictionary, got %d members", len(dict.Members))
	}
	if _, ok := dict.Get("sig1"); ok {
		t.Fatal("unexpected member in empty dictionary")
	}
}

func TestSentinelErrorsAreDistinct(t *testing.T) {
	errs := []error{
		httpsig.ErrMalformedHeader, httpsig.ErrLabelMissing,
		httpsig.ErrDuplicateComponent, httpsig.ErrCoverage,
		httpsig.ErrUnknownKey, httpsig.ErrKeyBinding,
		httpsig.ErrAlgorithmDenied, httpsig.ErrTimestamp,
		httpsig.ErrSignature, httpsig.ErrReplay,
		httpsig.ErrComponent, httpsig.ErrUnsupportedAlgorithm,
	}
	seen := map[string]bool{}
	for _, err := range errs {
		if !errors.Is(err, err) {
			t.Fatalf("sentinel not is-itself: %v", err)
		}
		if seen[err.Error()] {
			t.Fatalf("duplicate sentinel message: %v", err)
		}
		seen[err.Error()] = true
		if !strings.HasPrefix(err.Error(), "httpsig:") {
			t.Fatalf("sentinel %q lacks package prefix", err.Error())
		}
	}
}
