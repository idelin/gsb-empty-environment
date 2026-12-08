package recover_test

import (
	"bytes"
	"fmt"

	"formal.local/w09-2f5367618c"
)

// ExampleMachine shows the host integration shape: encode a stream with the
// reference writer, feed it through the state machine in arbitrary blocks,
// and consume records and damage events via handlers.
func ExampleMachine() {
	var encoded bytes.Buffer
	writer := recover.NewStreamWriter(&encoded)
	_ = writer.WriteRecord([]byte("reasoning-cache-entry-0"))
	_ = writer.WriteRecord([]byte("reasoning-cache-entry-1"))
	_ = writer.Close()

	machine := recover.New()
	machine.SetRecordHandler(func(record recover.Record) {
		fmt.Printf("record %d: %q (%d segments)\n", record.Index, record.Data, record.Segments)
	})
	machine.SetDamageHandler(func(damage recover.Damage) {
		fmt.Printf("damage: %s at [%d,%d)\n", damage.Kind, damage.Start, damage.End)
	})

	// A recovery host reads 64 KiB blocks; here the whole encoded stream is
	// fed in one Write, and byte-wise feeding is equivalent.
	_, _ = machine.Write(encoded.Bytes())
	stats := machine.Finish()
	fmt.Printf("records=%d damages=%d\n", stats.Records, stats.Damages)

	// Output:
	// record 1: "reasoning-cache-entry-0" (1 segments)
	// record 2: "reasoning-cache-entry-1" (1 segments)
	// records=2 damages=0
}

// ExampleDecodeBytes shows the one-call convenience helper used by hosts
// that already hold a complete stream buffer.
func ExampleDecodeBytes() {
	result, err := recover.DecodeBytes([]byte{})
	if err != nil {
		fmt.Println("error:", err)
		return
	}
	fmt.Printf("empty stream: records=%d damages=%d\n", len(result.Records), len(result.Damages))
	// Output: empty stream: records=0 damages=0
}
