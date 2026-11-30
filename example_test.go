package sqlguard_test

import (
	"fmt"

	sqlguard "formal.local/w27-7004008f12"
)

func ExampleGuard() {
	guard, err := sqlguard.NewGuard(sqlguard.Config{Dialect: sqlguard.PostgreSQL})
	if err != nil {
		panic(err)
	}
	if err := guard.Register("user-by-id", "SELECT id FROM users WHERE id = $1"); err != nil {
		panic(err)
	}

	safe := guard.Check("user-by-id", "SELECT id FROM users WHERE id = 42")
	attack := guard.Check("user-by-id", "SELECT id FROM users WHERE id = 42 OR 1=1")

	fmt.Println(safe.Allowed)
	fmt.Println(attack.Allowed)
	fmt.Println(attack.Findings[0].Code)
	// Output:
	// true
	// false
	// template_mismatch
}
