package prins_test

import (
	"testing"

	prins "formal.local/w05-cc8bebaf00"
)

func TestPublicPackageIsImportable(t *testing.T) {
	_, err := prins.NewVerifier(prins.Config{})
	if err == nil {
		t.Fatal("empty configuration unexpectedly accepted")
	}
	if code := prins.ErrorCodeOf(err); code != prins.CodeConfigurationInvalid {
		t.Fatalf("error code = %q, want %q", code, prins.CodeConfigurationInvalid)
	}
}
