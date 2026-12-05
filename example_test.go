package accesscheck_test

import (
	"fmt"

	ac "formal.local/w06-3e7d358d54"
)

func ExampleAccessCheck_appContainer() {
	user := ac.MustParseSID("S-1-5-21-1000-2000-3000-1001")
	packageSID := ac.MustParseSID("S-1-15-2-1111-2222")
	capabilitySID := ac.MustParseSID("S-1-15-3-1001")

	token := ac.AccessToken{
		User:           user,
		IntegrityLevel: ac.IntegrityMedium,
		IsAppContainer: true,
		PackageSID:     packageSID,
		CapabilitySIDs: []ac.SID{capabilitySID},
	}
	descriptor := ac.SecurityDescriptor{
		Owner: user,
		DACL: ac.NewDACL(
			ac.AllowACE(user, ac.FileReadData),
			ac.AllowACE(packageSID, ac.FileReadData),
		),
	}

	decision := ac.AccessCheck(token, descriptor, ac.FileReadData)
	fmt.Println(decision.Status)

	lpacToken := token
	lpacToken.IsLPAC = true
	traditionalACL := ac.SecurityDescriptor{
		Owner: user,
		DACL: ac.NewDACL(
			ac.AllowACE(user, ac.FileReadData),
			ac.AllowACE(ac.AllApplicationPackagesSID, ac.FileReadData),
		),
	}
	lpacDecision := ac.AccessCheck(lpacToken, traditionalACL, ac.FileReadData)
	fmt.Println(lpacDecision.Status)

	// Output:
	// ACCESS_ALLOWED
	// ACCESS_DENIED
}
