package stream

import "sync"

// Source is a named replayable input channel driver. It counts only data
// records and watermarks as offset-bearing elements; barriers are injected
// separately by the checkpoint coordinator and do not consume offsets.
type Source struct {
	mu     sync.Mutex
	name   string
	offset int64
}

// NewSource creates a source for channel name.
func NewSource(name string) *Source {
	return &Source{name: name}

}

// Name returns the channel name.
func (s *Source) Name() string { return s.name }

// Offset returns the number of records/watermarks delivered so far.
func (s *Source) Offset() int64 {
	s.mu.Lock()
	defer s.mu.Unlock()
	return s.offset
}

// Reset rewinds the source to offset zero (used by replay drivers).
func (s *Source) Reset() {
	s.mu.Lock()
	defer s.mu.Unlock()
	s.offset = 0
}

// SeekOffset positions the source at offset.
func (s *Source) SeekOffset(offset int64) {
	s.mu.Lock()
	defer s.mu.Unlock()
	s.offset = offset
}

// EmitRecord delivers record to op and advances the source offset.
func (s *Source) EmitRecord(op *Operator, record Record) error {
	if err := op.PushRecord(s.name, record); err != nil {
		return err
	}
	s.mu.Lock()
	s.offset++
	s.mu.Unlock()
	return nil
}

// EmitWatermark delivers ts to op and advances the source offset.
func (s *Source) EmitWatermark(op *Operator, ts int64) error {
	if err := op.PushWatermark(s.name, ts); err != nil {
		return err
	}
	s.mu.Lock()
	s.offset++
	s.mu.Unlock()
	return nil
}

// EmitBarrier injects a checkpoint barrier without changing the offset.
func (s *Source) EmitBarrier(op *Operator, checkpointID int64) error {
	return op.PushBarrier(s.name, checkpointID)
}
