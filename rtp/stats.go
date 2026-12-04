package rtp

import "fmt"

// Signed 24-bit two's-complement range used by the RTCP
// cumulative_packets_lost field (RFC 3550 section 6.4.1).
const (
	Signed24Min = -1 << 23  // -8388608
	Signed24Max = 1<<23 - 1 //  8388607
)

// EncodeSigned24 encodes v as a big-endian 24-bit signed two's-complement
// value. Values outside [-8388608, 8388607] are saturated to the range
// endpoints, matching the wire field width.
func EncodeSigned24(v int32) [3]byte {
	if v < Signed24Min {
		v = Signed24Min
	} else if v > Signed24Max {
		v = Signed24Max
	}
	u := uint32(v) & 0xffffff
	return [3]byte{byte(u >> 16), byte(u >> 8), byte(u)}
}

// DecodeSigned24 decodes a big-endian 24-bit signed two's-complement value.
// b must contain at least three bytes.
func DecodeSigned24(b []byte) int32 {
	if len(b) < 3 {
		panic(fmt.Sprintf("rtp: DecodeSigned24 needs 3 bytes, got %d", len(b)))
	}
	u := uint32(b[0])<<16 | uint32(b[1])<<8 | uint32(b[2])
	if u&0x800000 != 0 {
		return int32(u | 0xff000000) // sign-extend to 32 bits
	}
	return int32(u)
}

// JitterEstimator implements the RFC 3550 Appendix A.8 interarrival jitter
// estimate:
//
//	transit_i = arrival_i - RTP_timestamp_i
//	D_i        = transit_i - transit_{i-1}
//	J_i        = J_{i-1} + (|D_i| - J_{i-1}) / 16
//
// arrival and rtpTimestamp must be expressed in the same units (typically the
// RTP clock rate; use MillisToClockUnits to convert wall-clock milliseconds).
// All arithmetic uses uint32 modular wraparound for the transit difference,
// matching the reference C code, while the EWMA update uses signed integer
// division so negative corrections shrink J toward zero.
type JitterEstimator struct {
	// Transit is the most recent transit time (arrival - timestamp) modulo 2^32.
	Transit uint32
	// Jitter is the smoothed interarrival jitter J in clock units.
	Jitter uint32

	initialized bool
}

// Observe feeds one packet's RTP timestamp and arrival time (same units).
func (j *JitterEstimator) Observe(rtpTimestamp, arrival uint32) {
	transit := arrival - rtpTimestamp
	if j.initialized {
		d := int64(int32(transit - j.Transit)) // signed modular difference
		if d < 0 {
			d = -d
		}
		j.Jitter = uint32(int64(j.Jitter) + (d-int64(j.Jitter))/16)
	}
	j.Transit = transit
	j.initialized = true
}

// Reset clears the estimator.
func (j *JitterEstimator) Reset() { *j = JitterEstimator{} }

// MillisToClockUnits converts a millisecond duration to RTP clock units for
// the given clock rate (e.g. 90000 for video, 48000 for Opus).
func MillisToClockUnits(millis int64, clockRate uint32) uint32 {
	if clockRate == 0 {
		return uint32(millis)
	}
	return uint32(millis * int64(clockRate) / 1000)
}

// ClockUnitsToMillis converts RTP clock units to milliseconds.
func ClockUnitsToMillis(units uint32, clockRate uint32) int64 {
	if clockRate == 0 {
		return int64(units)
	}
	return int64(units) * 1000 / int64(clockRate)
}
