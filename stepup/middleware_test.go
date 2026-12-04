package stepup_test

import (
	"context"
	"encoding/json"
	"errors"
	"io"
	"net/http"
	"net/http/httptest"
	"strings"
	"testing"
	"time"

	"formal.local/w05-f5a836c0bc/stepup"
)

func businessHandler(called *int) http.Handler {
	return http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		*called++
		w.Header().Set("Content-Type", "application/json")
		w.WriteHeader(http.StatusOK)
		_, _ = io.WriteString(w, `{"status":"transfer-accepted"}`)
	})
}

func requestWithClaims(t *testing.T, claims stepup.Claims) *http.Request {
	t.Helper()
	req := httptest.NewRequest(http.MethodPost, "/v1/payments/transfer", strings.NewReader(`{"amount":100000}`))
	req = req.WithContext(stepup.WithClaims(context.Background(), claims))
	return req
}

func TestMiddlewareBlocksLowAssuranceRequest(t *testing.T) {
	policy := mustPolicy(t, []string{acrLoa1, acrLoa2, acrLoa3}, acrLoa2, 300*time.Second)
	var businessCalls int
	middleware := stepup.NewMiddleware(policy, stepup.ContextClaimsExtractor)
	middleware.Now = func() time.Time { return fixedBase }
	handler := middleware.Wrap(businessHandler(&businessCalls))

	lowClaims := stepup.Claims{
		Subject:  sessionUser,
		ACR:      acrLoa1,
		AMR:      []string{"pwd"},
		AuthTime: fixedBase.Unix() - 600, // also beyond max_age
	}
	recorder := httptest.NewRecorder()
	handler.ServeHTTP(recorder, requestWithClaims(t, lowClaims))

	if businessCalls != 0 {
		t.Fatalf("business handler invoked %d times despite insufficient auth", businessCalls)
	}
	if recorder.Code != http.StatusUnauthorized {
		t.Fatalf("status = %d, want 401", recorder.Code)
	}
	wantHeader := `Bearer error="insufficient_user_authentication", acr_values="urn:example:acr:loa1 urn:example:acr:loa2 urn:example:acr:loa3", max_age="300"`
	if got := recorder.Header().Get("WWW-Authenticate"); got != wantHeader {
		t.Fatalf("WWW-Authenticate mismatch\n got: %s\nwant: %s", got, wantHeader)
	}
	if contentType := recorder.Header().Get("Content-Type"); !strings.HasPrefix(contentType, "application/json") {
		t.Errorf("Content-Type = %q, want application/json", contentType)
	}

	var body struct {
		Error   string   `json:"error"`
		Reasons []string `json:"reasons"`
	}
	if err := json.Unmarshal(recorder.Body.Bytes(), &body); err != nil {
		t.Fatalf("decode denial body: %v (body=%s)", err, recorder.Body.String())
	}
	if body.Error != stepup.ErrorInsufficientUserAuthentication {
		t.Errorf("body error = %q", body.Error)
	}
	if len(body.Reasons) != 2 {
		t.Errorf("denial reasons = %v, want acr_insufficient and auth_time_stale", body.Reasons)
	}
}

func TestMiddlewareAllowsSufficientRequest(t *testing.T) {
	policy := paymentPolicy(t)
	var businessCalls int
	middleware := stepup.NewMiddleware(policy, stepup.ContextClaimsExtractor)
	middleware.Now = func() time.Time { return fixedBase.Add(5 * time.Second) }
	handler := middleware.Wrap(businessHandler(&businessCalls))

	strongClaims := stepup.Claims{
		Subject:  sessionUser,
		ACR:      acrLoa3,
		AMR:      []string{"pwd", "mfa", "hardware-key"},
		AuthTime: fixedBase.Unix() + 4,
	}
	recorder := httptest.NewRecorder()
	handler.ServeHTTP(recorder, requestWithClaims(t, strongClaims))

	if businessCalls != 1 {
		t.Fatalf("business handler calls = %d, want 1", businessCalls)
	}
	if recorder.Code != http.StatusOK {
		t.Fatalf("status = %d, want 200; body=%s", recorder.Code, recorder.Body.String())
	}
	if !strings.Contains(recorder.Body.String(), "transfer-accepted") {
		t.Errorf("business response body missing: %s", recorder.Body.String())
	}
	if header := recorder.Header().Get("WWW-Authenticate"); header != "" {
		t.Errorf("allowed request must not carry WWW-Authenticate, got %q", header)
	}
}

func TestMiddlewareMissingIdentityStillChallenges(t *testing.T) {
	policy := paymentPolicy(t)
	var businessCalls int
	handler := stepup.NewMiddleware(policy, stepup.ContextClaimsExtractor).Wrap(businessHandler(&businessCalls))

	req := httptest.NewRequest(http.MethodGet, "/v1/transfers", nil) // no claims in context
	recorder := httptest.NewRecorder()
	handler.ServeHTTP(recorder, req)

	if businessCalls != 0 {
		t.Fatal("business handler must not run without identity claims")
	}
	if recorder.Code != http.StatusUnauthorized {
		t.Fatalf("status = %d, want 401", recorder.Code)
	}
	if header := recorder.Header().Get("WWW-Authenticate"); !strings.Contains(header, `error="insufficient_user_authentication"`) {
		t.Fatalf("missing-identity challenge header = %q", header)
	}
}

func TestMiddlewareInvalidPolicyReturns500(t *testing.T) {
	var businessCalls int
	handler := stepup.NewMiddleware(stepup.Policy{}, stepup.ContextClaimsExtractor).Wrap(businessHandler(&businessCalls))
	recorder := httptest.NewRecorder()
	handler.ServeHTTP(recorder, requestWithClaims(t, stepup.Claims{Subject: "u"}))
	if recorder.Code != http.StatusInternalServerError {
		t.Fatalf("status = %d, want 500", recorder.Code)
	}
	if businessCalls != 0 {
		t.Fatal("business handler must not run with invalid policy")
	}
}

// TestMiddlewareFullStepUpFlow exercises the complete server-side sequence:
// low-assurance request -> 401 challenge ticket -> step-up verification of
// the new credential -> retried business request accepted.
func TestMiddlewareFullStepUpFlow(t *testing.T) {
	policy := paymentPolicy(t)
	clock := newFakeClock(fixedBase)
	store := stepup.NewChallengeStoreWithClock(10*time.Minute, clock.current)

	var businessCalls int
	middleware := stepup.NewMiddleware(policy, stepup.ContextClaimsExtractor)
	middleware.Now = clock.current
	middleware.Store = store
	handler := middleware.Wrap(businessHandler(&businessCalls))

	// Phase 1: original low-assurance session is blocked and a ticket issued.
	lowClaims := stepup.Claims{
		Subject:  sessionUser,
		ACR:      acrLoa1,
		AMR:      []string{"pwd"},
		AuthTime: fixedBase.Unix() - 300,
	}
	first := httptest.NewRecorder()
	handler.ServeHTTP(first, requestWithClaims(t, lowClaims))
	if first.Code != http.StatusUnauthorized {
		t.Fatalf("phase 1 status = %d, want 401", first.Code)
	}
	ticketID := first.Header().Get("X-Step-Up-Challenge-Id")
	if ticketID == "" {
		t.Fatal("expected X-Step-Up-Challenge-Id ticket header")
	}
	if businessCalls != 0 {
		t.Fatal("business handler must not run in phase 1")
	}

	// Phase 2: client completes step-up; validator checks the new credential.
	clock.advance(3 * time.Second)
	verifier := stepup.NewStepUpVerifier(policy, store)
	verifier.Now = clock.current
	upgraded := stepup.Claims{
		Subject:  sessionUser,
		ACR:      acrLoa3,
		AMR:      []string{"pwd", "mfa", "otp"},
		AuthTime: fixedBase.Unix() + 1, // strictly after challenge baseline
	}
	if err := verifier.VerifyTicket(ticketID, upgraded); err != nil {
		t.Fatalf("step-up verification failed: %v", err)
	}

	// Phase 3: client retries the business request with the upgraded credential.
	retry := httptest.NewRecorder()
	handler.ServeHTTP(retry, requestWithClaims(t, upgraded))
	if retry.Code != http.StatusOK {
		t.Fatalf("phase 3 status = %d, want 200; body=%s", retry.Code, retry.Body.String())
	}
	if businessCalls != 1 {
		t.Fatalf("business calls = %d, want 1", businessCalls)
	}

	// Phase 4: a replay of the original low credential against a fresh
	// challenge ticket is blocked by the validator.
	second := httptest.NewRecorder()
	handler.ServeHTTP(second, requestWithClaims(t, lowClaims))
	secondTicket := second.Header().Get("X-Step-Up-Challenge-Id")
	if second.Code != http.StatusUnauthorized || secondTicket == "" {
		t.Fatalf("phase 4 challenge: code=%d ticket=%q", second.Code, secondTicket)
	}
	replayVerifier := stepup.NewStepUpVerifier(policy, store)
	replayVerifier.Now = clock.current
	if err := replayVerifier.VerifyTicket(secondTicket, lowClaims); !errors.Is(err, stepup.ErrReplayed) {
		t.Fatalf("old credential against fresh ticket error = %v, want ErrReplayed", err)
	}
}

func TestMiddlewareContextHelper(t *testing.T) {
	policy := mustPolicy(t, []string{acrLoa2}, acrLoa2, time.Minute)
	var called bool
	next := http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		called = true
		w.WriteHeader(http.StatusNoContent)
	})
	handler := stepup.ContextMiddleware(policy, next)

	claims := stepup.Claims{Subject: "u1", ACR: acrLoa2, AuthTime: time.Now().Unix()}
	recorder := httptest.NewRecorder()
	handler.ServeHTTP(recorder, requestWithClaims(t, claims))
	if !called || recorder.Code != http.StatusNoContent {
		t.Fatalf("context middleware: called=%v code=%d", called, recorder.Code)
	}
}
