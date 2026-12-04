package stepup_test

import (
	"bytes"
	"errors"
	"net/http"
	"net/http/httptest"
	"strings"
	"testing"
	"time"

	"formal.local/w05-f5a836c0bc/stepup"
)

func TestChallengeHeaderCanonical(t *testing.T) {
	policy := mustPolicy(t, []string{"acr.loa1", "acr.loa2"}, "", 5*time.Minute)
	challenge := stepup.NewChallenge(policy, []stepup.FailureReason{stepup.ReasonACRInsufficient}, fixedBase)

	got := challenge.HeaderValue()
	want := `Bearer error="insufficient_user_authentication", acr_values="acr.loa1 acr.loa2", max_age="300"`
	if got != want {
		t.Fatalf("canonical header mismatch\n got: %s\nwant: %s", got, want)
	}

	parsed, err := stepup.ParseChallengeHeader(got)
	if err != nil {
		t.Fatalf("ParseChallengeHeader: %v", err)
	}
	if parsed.Scheme != "Bearer" {
		t.Errorf("scheme = %q, want Bearer", parsed.Scheme)
	}
	if parsed.Params["error"] != stepup.ErrorInsufficientUserAuthentication {
		t.Errorf("error param = %q", parsed.Params["error"])
	}
	if parsed.Params["acr_values"] != "acr.loa1 acr.loa2" {
		t.Errorf("acr_values param = %q", parsed.Params["acr_values"])
	}
	if parsed.Params["max_age"] != "300" {
		t.Errorf("max_age param = %q", parsed.Params["max_age"])
	}

	acrList := stepup.ParseACRValues(parsed.Params["acr_values"])
	if len(acrList) != 2 || acrList[0] != "acr.loa1" || acrList[1] != "acr.loa2" {
		t.Errorf("ParseACRValues = %v", acrList)
	}

	if !challenge.IssuedAt.Equal(fixedBase) {
		t.Errorf("IssuedAt = %v, want %v", challenge.IssuedAt, fixedBase)
	}
}

func TestChallengeHeaderIncludesAllPolicyParameters(t *testing.T) {
	policy := paymentPolicy(t)
	challenge := stepup.NewChallenge(policy, []stepup.FailureReason{
		stepup.ReasonACRInsufficient,
		stepup.ReasonAuthTimeStale,
	}, fixedBase)
	header := challenge.HeaderValue()

	for _, fragment := range []string{
		`Bearer `,
		`error="insufficient_user_authentication"`,
		`acr_values="urn:example:acr:loa1 urn:example:acr:loa2 urn:example:acr:loa3"`,
		`max_age="300"`,
	} {
		if !strings.Contains(header, fragment) {
			t.Errorf("header %q missing expected fragment %q", header, fragment)
		}
	}
}

func TestParseChallengeHeaderRFCExample(t *testing.T) {
	value := `Bearer error="insufficient_user_authentication", error_description="More recent authentication is required", max_age="5"`
	parsed, err := stepup.ParseChallengeHeader(value)
	if err != nil {
		t.Fatalf("ParseChallengeHeader: %v", err)
	}
	if parsed.Params["error"] != "insufficient_user_authentication" {
		t.Errorf("error = %q", parsed.Params["error"])
	}
	if parsed.Params["error_description"] != "More recent authentication is required" {
		t.Errorf("error_description = %q", parsed.Params["error_description"])
	}
	if parsed.Params["max_age"] != "5" {
		t.Errorf("max_age = %q", parsed.Params["max_age"])
	}
}

func TestQuoteParameterValueRFC9110Escaping(t *testing.T) {
	tests := []struct {
		name  string
		input string
		want  string
	}{
		{name: "plain token", input: "myACR", want: `"myACR"`},
		{name: "double quote escaped", input: `a"b`, want: `"a\"b"`},
		{name: "backslash escaped", input: `a\b`, want: `"a\\b"`},
		{name: "quote and backslash", input: `a"b\c"d`, want: `"a\"b\\c\"d"`},
		{name: "space preserved", input: "loa1 loa2", want: `"loa1 loa2"`},
		{name: "tab preserved", input: "a\tb", want: "\"a\tb\""},
		{name: "CR neutralized", input: "a\rb", want: `"a?b"`},
		{name: "LF neutralized", input: "a\nb", want: `"a?b"`},
		{name: "CRLF neutralized", input: "a\r\nb", want: `"a??b"`},
		{name: "control byte neutralized", input: "a\x00b", want: `"a?b"`},
	}
	for _, tc := range tests {
		t.Run(tc.name, func(t *testing.T) {
			if got := stepup.QuoteParameterValue(tc.input); got != tc.want {
				t.Errorf("QuoteParameterValue(%q) = %q, want %q", tc.input, got, tc.want)
			}
		})
	}
}

func TestChallengeHeaderInjectionNeutralized(t *testing.T) {
	// Attacker-influenced (or misconfigured) ACR value carrying quote
	// closing and CRLF header injection attempts.
	malicious := "urn:evil/loa\"x\r\nX-Injected: pwned\r\n"
	policy := mustPolicy(t, []string{malicious, acrLoa2}, "", time.Minute)
	challenge := stepup.NewChallenge(policy, []stepup.FailureReason{stepup.ReasonACRInsufficient}, fixedBase)

	raw := challenge.HeaderValue()
	if strings.ContainsAny(raw, "\r\n") {
		t.Fatalf("challenge header value contains raw CR/LF bytes: %q", raw)
	}
	if !strings.Contains(raw, `\"x`) {
		t.Fatalf("embedded quote was not escaped: %q", raw)
	}
	if !strings.HasPrefix(raw, `Bearer error="insufficient_user_authentication", acr_values="`) {
		t.Fatalf("unexpected header prefix: %q", raw)
	}

	recorder := httptest.NewRecorder()
	challenge.Apply(recorder)
	if recorder.Code != http.StatusUnauthorized {
		t.Fatalf("Apply status = %d, want 401", recorder.Code)
	}
	if injected := recorder.Header().Get("X-Injected"); injected != "" {
		t.Fatalf("header injection succeeded, X-Injected = %q", injected)
	}

	// Serialize the header map exactly as net/http would write it and prove
	// no injected header line appears on the wire.
	var wire bytes.Buffer
	if err := recorder.Header().Write(&wire); err != nil {
		t.Fatalf("Header.Write: %v", err)
	}
	for _, line := range strings.Split(wire.String(), "\r\n") {
		if strings.HasPrefix(line, "X-Injected:") {
			t.Fatalf("injected header line serialized to wire: %q", line)
		}
		if strings.HasPrefix(line, "Www-Authenticate:") && strings.Count(line, "Www-Authenticate:") != 1 {
			t.Fatalf("WWW-Authenticate line looks split: %q", line)
		}
	}

	// The escaped challenge must still parse as a single coherent challenge.
	parsed, err := stepup.ParseChallengeHeader(recorder.Header().Get("WWW-Authenticate"))
	if err != nil {
		t.Fatalf("ParseChallengeHeader after sanitization: %v", err)
	}
	if parsed.Params["error"] != stepup.ErrorInsufficientUserAuthentication {
		t.Fatalf("error param lost after escaping: %q", parsed.Params["error"])
	}
	if !strings.Contains(parsed.Params["acr_values"], "urn:evil/loa") {
		t.Fatalf("acr_values content not preserved as one parameter: %q", parsed.Params["acr_values"])
	}
}

func TestChallengeApplySets401AndHeader(t *testing.T) {
	policy := paymentPolicy(t)
	challenge := stepup.NewChallenge(policy, []stepup.FailureReason{stepup.ReasonAuthTimeStale}, fixedBase)
	recorder := httptest.NewRecorder()
	challenge.Apply(recorder)

	if recorder.Code != http.StatusUnauthorized {
		t.Errorf("status = %d, want %d", recorder.Code, http.StatusUnauthorized)
	}
	header := recorder.Header().Get("WWW-Authenticate")
	if header == "" {
		t.Fatal("WWW-Authenticate header not set")
	}
	if !strings.Contains(header, `error="insufficient_user_authentication"`) {
		t.Errorf("header missing error code: %s", header)
	}
}

func TestNewChallengeForClaimsBindsSubject(t *testing.T) {
	policy := paymentPolicy(t)
	original := stepup.Claims{Subject: sessionUser, ACR: acrLoa1, AuthTime: fixedBase.Unix()}
	challenge := stepup.NewChallengeForClaims(policy, original,
		[]stepup.FailureReason{stepup.ReasonACRInsufficient}, fixedBase)
	if challenge.Subject != sessionUser {
		t.Fatalf("challenge subject = %q, want %q", challenge.Subject, sessionUser)
	}
	if !challenge.IssuedAt.Equal(fixedBase) {
		t.Fatalf("IssuedAt = %v, want %v", challenge.IssuedAt, fixedBase)
	}
	if challenge.HeaderValue() == "" {
		t.Fatal("header value must not be empty")
	}
}

func TestReasonOfUnknown(t *testing.T) {
	if reason := stepup.ReasonOf(errors.New("plain")); reason != "" {
		t.Errorf("ReasonOf(plain error) = %q, want empty", reason)
	}
}
