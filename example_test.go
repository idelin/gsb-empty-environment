package syslog_test

import (
	"fmt"

	syslog "formal.local/w11-b15cd80014"
)

func ExampleParse() {
	stream := []byte("<13>1 2024-01-02T03:04:05.123Z gateway auth 42 login [exampleSDID@1 level=\"info\" trace=\"a\\]b\"] hello\n")
	events, err := syslog.Parse(stream)
	if err != nil {
		panic(err)
	}
	event := events[0]
	fmt.Printf("%d %s %s %q\n", event.Priority, event.MsgID, event.SD("exampleSDID@1")["level"], event.SD("exampleSDID@1")["trace"])
	fmt.Println(event.Message)

	// Output:
	// 13 login info "a]b"
	// hello
}
