package stepup_test

import (
	"context"
	"fmt"
	"net/http"
	"net/http/httptest"
	"time"

	"formal.local/w05-f5a836c0bc/stepup"
)

// ExampleNewMiddleware demonstrates wiring the step-up middleware in front
// of a payment handler with verified claims placed in the context.
func ExampleNewMiddleware() {
	policy, err := stepup.NewPolicy(
		[]string{"urn:example:acr:loa2", "urn:example:acr:loa3"},
		"urn:example:acr:loa2",
		300*time.Second,
	)
	if err != nil {
		panic(err)
	}

	paymentHandler := http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		w.WriteHeader(http.StatusOK)
	})
	middleware := stepup.NewMiddleware(policy, stepup.ContextClaimsExtractor)
	handler := middleware.Wrap(paymentHandler)

	claims := stepup.Claims{
		Subject:  "user-42",
		ACR:      "urn:example:acr:loa3",
		AMR:      []string{"pwd", "mfa"},
		AuthTime: time.Now().Unix(),
	}
	req := httptest.NewRequest(http.MethodPost, "/v1/payments", nil)
	req = req.WithContext(stepup.WithClaims(context.Background(), claims))
	recorder := httptest.NewRecorder()
	handler.ServeHTTP(recorder, req)

	fmt.Println(recorder.Code)
	// Output: 200
}
