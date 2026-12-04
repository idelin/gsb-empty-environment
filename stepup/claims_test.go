package stepup_test

import (
	"errors"
	"testing"

	"formal.local/w05-f5a836c0bc/stepup"
)

func TestParseClaimsJSONRoundTrip(t *testing.T) {
	payload := []byte(`{
		"sub": "user-42",
		"acr": "urn:example:acr:loa3",
		"amr": ["pwd", "mfa", "otp"],
		"auth_time": 1700000001,
		"iss": "https://idp.example",
		"exp": 1700003600
	}`)
	claims, err := stepup.ParseClaimsJSON(payload)
	if err != nil {
		t.Fatalf("ParseClaimsJSON: %v", err)
	}
	if claims.Subject != sessionUser {
		t.Errorf("Sub = %q", claims.Subject)
	}
	if claims.ACR != acrLoa3 {
		t.Errorf("ACR = %q", claims.ACR)
	}
	if len(claims.AMR) != 3 || claims.AMR[1] != "mfa" {
		t.Errorf("AMR = %v", claims.AMR)
	}
	if claims.AuthTime != 1700000001 {
		t.Errorf("AuthTime = %d", claims.AuthTime)
	}
	if err := claims.Validate(); err != nil {
		t.Errorf("Validate: %v", err)
	}
}

func TestParseAuthTimeRejectsNegativeAndOverflow(t *testing.T) {
	tests := []struct {
		name  string
		value any
	}{
		{name: "negative int64", value: int64(-1)},
		{name: "negative int", value: -42},
		{name: "negative json number", value: jsonNumber("-7")},
		{name: "int64 overflow literal", value: jsonNumber("9223372036854775808")},
		{name: "uint64 overflow literal", value: jsonNumber("18446744073709551616")},
		{name: "huge exponent", value: jsonNumber("1e20")},
		{name: "negative string", value: "-12"},
		{name: "overflow string", value: "99999999999999999999999"},
		{name: "fractional seconds", value: 1700000000.5},
		{name: "NaN", value: nanFloat()},
		{name: "unsupported type", value: true},
	}
	for _, tc := range tests {
		t.Run(tc.name, func(t *testing.T) {
			_, err := stepup.ParseAuthTime(tc.value)
			if !errors.Is(err, stepup.ErrAuthTimeInvalid) {
				t.Fatalf("ParseAuthTime(%v) error = %v, want errors.Is ErrAuthTimeInvalid", tc.value, err)
			}
		})
	}
}

func TestParseClaimsJSONTamperedAuthTime(t *testing.T) {
	cases := map[string]string{
		"negative":        `{"sub":"u1","auth_time":-1}`,
		"overflow":        `{"sub":"u1","auth_time":99999999999999999999999}`,
		"overflow string": `{"sub":"u1","auth_time":"-3"}`,
	}
	for name, payload := range cases {
		t.Run(name, func(t *testing.T) {
			_, err := stepup.ParseClaimsJSON([]byte(payload))
			if !errors.Is(err, stepup.ErrAuthTimeInvalid) {
				t.Fatalf("ParseClaimsJSON error = %v, want ErrAuthTimeInvalid", err)
			}
		})
	}
}

func TestClaimsFromMapAMRVariants(t *testing.T) {
	claims, err := stepup.ClaimsFromMap(map[string]any{
		"sub":       "u1",
		"acr":       acrLoa2,
		"amr":       []any{"pwd", "mfa"},
		"auth_time": int64(1700000000),
	})
	if err != nil {
		t.Fatalf("ClaimsFromMap array: %v", err)
	}
	if len(claims.AMR) != 2 || claims.AMR[0] != "pwd" || claims.AMR[1] != "mfa" {
		t.Errorf("AMR = %v", claims.AMR)
	}

	single, err := stepup.ClaimsFromMap(map[string]any{"amr": "mfa"})
	if err != nil {
		t.Fatalf("ClaimsFromMap string amr: %v", err)
	}
	if len(single.AMR) != 1 || single.AMR[0] != "mfa" {
		t.Errorf("single-string AMR = %v", single.AMR)
	}

	if _, err := stepup.ClaimsFromMap(map[string]any{"sub": 42}); err == nil {
		t.Error("non-string sub should fail")
	}
	if _, err := stepup.ClaimsFromMap(map[string]any{"amr": 123}); err == nil {
		t.Error("non-array/string amr should fail")
	}
}
