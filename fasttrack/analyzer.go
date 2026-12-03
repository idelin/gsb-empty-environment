package fasttrack

// Analyzer is the common event interface implemented by FastTrack and Djit+.
// It is useful for replaying one trace through both detectors without
// algorithm-specific test code.
type Analyzer interface {
	Read(thread, variable int) *Race
	Write(thread, variable int) *Race
	Access(thread, variable int, kind AccessKind) *Race
	Acquire(thread, lock int) error
	Release(thread, lock int) error
	Fork(parent, child int) error
	Join(parent, child int) error
	Barrier(thread, barrier, participants int) error
	Send(thread, channel int) error
	Receive(thread, channel int) error
	Finish(thread int) error
	Races() []Race
	Stats() Stats
	Threads() int
}

var (
	_ Analyzer = (*FastTrack)(nil)
	_ Analyzer = (*Djit)(nil)
)

// Algorithm selects an analyzer implementation.
type Algorithm uint8

const (
	AlgorithmFastTrack Algorithm = iota
	AlgorithmDjit
)

// NewAnalyzer constructs the selected detector.
func NewAnalyzer(algorithm Algorithm, threads int) Analyzer {
	switch algorithm {
	case AlgorithmDjit:
		return NewDjit(threads)
	default:
		return New(threads)
	}
}
