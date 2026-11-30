package quic

import "time"

// SentPacket describes a packet that has been sent and not yet acknowledged or
// declared lost.
//
// AckEliciting and InFlight are independent flags. An ack-eliciting packet is
// always in flight (RFC 9002 Section 2), so InFlight is forced to true when
// AckEliciting is set. A packet that contains only PADDING is in flight but
// not ack-eliciting; an ACK-only packet is neither.
type SentPacket struct {
	Space        SpaceID
	PacketNumber PacketNumber
	TimeSent     time.Time
	Size         int
	AckEliciting bool
	InFlight     bool
	ECN          ECNCodepoint
}

// packetNumberSpace holds the sent-packet table and derived state for one
// packet number space.
type packetNumberSpace struct {
	id        SpaceID
	discarded bool

	packets []*SentPacket // ascending packet number

	largestSent PacketNumber
	hasSent     bool

	largestAcked    PacketNumber
	hasLargestAcked bool

	timeOfLastAckEliciting time.Time
	ackElicitingInFlight   int
	bytesInFlight          int

	lossTime time.Time

	lastECN    ECNCounts
	hasLastECN bool
}

func (s *packetNumberSpace) insert(p *SentPacket) error {
	if s.hasSent && p.PacketNumber <= s.largestSent {
		return ErrPacketNumberNotIncreasing
	}
	s.packets = append(s.packets, p)
	s.largestSent = p.PacketNumber
	s.hasSent = true
	return nil
}

// takeAcked splits the sent-packet table into newly acknowledged packets and
// everything else. Ranges must have been normalized (sorted, merged).
func (s *packetNumberSpace) takeAcked(f *AckFrame) (acked, kept []*SentPacket) {
	ri := 0
	for _, p := range s.packets {
		for ri < len(f.Ranges) && f.Ranges[ri].Largest < p.PacketNumber {
			ri++
		}
		if ri < len(f.Ranges) && f.Ranges[ri].Smallest <= p.PacketNumber {
			acked = append(acked, p)
		} else {
			kept = append(kept, p)
		}
	}
	return acked, kept
}
