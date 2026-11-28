package igmpv3_test

import (
	"fmt"

	igmp "prescreen.local/ps-52670e2501"
)

func ExampleRouter() {
	group := igmp.MustParseSource("239.1.1.1")
	source := igmp.MustParseSource("192.0.2.1")
	other := igmp.MustParseSource("192.0.2.2")

	r := igmp.NewRouter(igmp.Config{
		RouterAddress: igmp.MustParseSource("192.0.2.254"),
	})
	r.ProcessRecordType(group, igmp.RecordModeIsInclude, source)

	fmt.Println(r.ShouldForward(source, group))
	fmt.Println(r.ShouldForward(other, group))
	// Output:
	// true
	// false
}
