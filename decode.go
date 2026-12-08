package recover

import (
	"bytes"
	"io"
)

// Result is the collected output of DecodeAll/DecodeBytes. Unlike Machine,
// which stays bounded, Result retains every record (with owned copies) and
// every damage event for callers that want the full in-memory outcome.
type Result struct {
	Records []Record
	Damages []Damage
	Stats   Stats
}

// DecodeAll reads r in 64 KiB blocks and runs the streaming state machine to
// completion. The block size is the reference recovery-host read size; the
// state machine itself is chunk-agnostic.
func DecodeAll(r io.Reader, opts ...Option) (*Result, error) {
	machine := New(opts...)
	result := &Result{}

	machine.SetRecordHandler(func(record Record) {
		data := make([]byte, len(record.Data))
		copy(data, record.Data)
		result.Records = append(result.Records, Record{
			Index:    record.Index,
			Data:     data,
			Start:    record.Start,
			End:      record.End,
			Segments: record.Segments,
		})
	})
	machine.SetDamageHandler(func(damage Damage) {
		result.Damages = append(result.Damages, damage)
	})

	buffer := make([]byte, DefaultBlockSize)
	for {
		n, err := r.Read(buffer)
		if n > 0 {
			if _, writeErr := machine.Write(buffer[:n]); writeErr != nil {
				return result, writeErr
			}
		}
		if err == io.EOF {
			break
		}
		if err != nil {
			return result, err
		}
	}
	result.Stats = machine.Finish()
	return result, nil
}

// DecodeBytes runs the state machine over an in-memory stream and returns the
// collected records and damage events.
func DecodeBytes(data []byte, opts ...Option) (*Result, error) {
	return DecodeAll(bytes.NewReader(data), opts...)
}
