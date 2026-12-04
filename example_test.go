package nar_test

import (
	"errors"
	"fmt"

	nar "formal.local/w05-cba026c175"
)

func ExampleValidate() {
	// In a real admission service the bytes come from the upload stream;
	// here the test helper builds a canonical NAR with one regular file.
	data := archive(directoryNode(
		entry("hello.txt", regularNode([]byte("hello\n"), false)),
	))

	report, err := nar.ValidateBytes(data)
	if err != nil {
		var violation *nar.Violation
		if errors.As(err, &violation) {
			fmt.Printf("rejected: %s at offset %d\n", violation.Code, violation.Offset)
			return
		}
		panic(err)
	}

	file := report.Find("hello.txt")
	fmt.Printf("valid: regular=%d hello.txt size=%d\n", report.RegularCount, file.Size)
	// Output: valid: regular=1 hello.txt size=6
}
