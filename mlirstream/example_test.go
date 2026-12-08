package mlirstream_test

import (
	"fmt"

	"formal.local/w09-9a53813aa1/mlirstream"
)

func Example() {
	input := `module {
  "arith.constant"() {value = dense<"00FF"> : tensor<2xi8>} : i32
}`

	l := mlirstream.New(mlirstream.HandlerFunc(func(ev mlirstream.Event) error {
		switch ev.Kind {
		case mlirstream.EvRegionOpen:
			fmt.Println("region open @", ev.Range.Start.Offset)
		case mlirstream.EvDenseBytes:
			fmt.Printf("dense bytes: % x\n", ev.Payload)
		case mlirstream.EvAttrKey:
			fmt.Println("attr key:", string(ev.Text))
		}
		return nil
	}))

	// Feed one byte at a time; arbitrary chunk sizes produce identical events.
	for i := 0; i < len(input); i++ {
		if _, err := l.Write([]byte{input[i]}); err != nil {
			fmt.Println("error:", err)
			return
		}
	}
	if err := l.Close(); err != nil {
		fmt.Println("error:", err)
	}
	// Output:
	// region open @ 7
	// attr key: value
	// dense bytes: 00 ff
}
