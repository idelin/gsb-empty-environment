package broker

const (
	// SequenceBits is the number of bits in the signed Kafka producer sequence.
	SequenceBits = 31
	// MaxSequence is the largest sequence number before wrapping to zero.
	MaxSequence int32 = 1<<SequenceBits - 1
	// MaxSequenceNumber is an alias retained for callers that prefer the
	// longer spelling.
	MaxSequenceNumber = MaxSequence

	sequenceModulus   int64 = 1 << SequenceBits
	sequenceHalfRange int64 = 1 << (SequenceBits - 1)
)

// NextSequence advances a 31-bit producer sequence and wraps INT32_MAX to 0.
func NextSequence(sequence int32) int32 {
	if sequence < 0 || sequence > MaxSequence {
		return sequence
	}
	if sequence == MaxSequence {
		return 0
	}
	return sequence + 1
}

// SequenceDistance returns the forward modular distance from one sequence to
// another in the 31-bit sequence space. The result is in [0, 2^31-1].
func SequenceDistance(from, to int32) int64 {
	distance := (int64(to) - int64(from)) % sequenceModulus
	if distance < 0 {
		distance += sequenceModulus
	}
	return distance
}

// SequenceSpan returns how many sequence numbers are covered by an inclusive
// [base, last] interval. A valid span is in [1, 2^31].
func SequenceSpan(base, last int32) int64 {
	return SequenceDistance(base, last) + 1
}

func validSequence(sequence int32) bool {
	return sequence >= 0 && sequence <= MaxSequence
}

// A candidate more than half the sequence space behind the expected value is
// treated as a retransmission. This avoids a meaningless "ahead" reading when
// the arithmetic crosses INT32_MAX.
func sequenceIsAhead(candidate, expected int32) bool {
	distance := SequenceDistance(expected, candidate)
	return distance > 0 && distance < sequenceHalfRange
}
