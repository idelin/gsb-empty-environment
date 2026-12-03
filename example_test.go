package dane_test

import (
	"fmt"

	dane "formal.local/w04-f7a0b3d236"
)

func ExampleTLSAOwnerName() {
	fmt.Println(dane.TLSAOwnerName("mail.example.com", 443, "tcp"))
	// Output: _443._tcp.mail.example.com
}
