package amt

import (
	"encoding/binary"
	"errors"
	"fmt"
	"net"
)

const (
	IGMPv3ReportType byte = 0x22
	MLDv2ReportType  byte = 0x8f

	igmpV3HeaderSize = 8
	mldV2HeaderSize  = 8
	igmpRecordBase   = 8
	mldRecordBase    = 20
)

// ReportFamily identifies the protocol carried in a Membership Update.
type ReportFamily uint8

const (
	ReportUnknown ReportFamily = iota
	ReportIGMPv3
	ReportMLDv2
)

// GroupRecord is one IGMPv3 or MLDv2 group record.
type GroupRecord struct {
	// RecordType is the IGMPv3/MLDv2 group record type (1..6).
	RecordType byte
	// AuxDataLength is the auxiliary data length in 32-bit words.
	AuxDataLength int
	// Group is the multicast group address, normalized to 4 bytes for IPv4.
	Group net.IP
	// Sources is the record source list, normalized to 4 or 16 bytes.
	Sources []net.IP
	// AuxData is the exact auxiliary data bytes.
	AuxData []byte
}

// Report is a parsed IGMPv3 Membership Report or MLDv2 Listener Report.
type Report struct {
	Family      ReportFamily
	MessageType byte
	Checksum    uint16
	// ChecksumValid reports whether the transport/protocol checksum verifies.
	ChecksumValid bool
	Records       []GroupRecord
	// Raw is the protocol message itself, excluding any encapsulating IP header.
	Raw []byte
}

// Groups returns the distinct multicast group addresses in record order.
func (r *Report) Groups() []net.IP {
	seen := make(map[string]struct{}, len(r.Records))
	groups := make([]net.IP, 0, len(r.Records))
	for _, record := range r.Records {
		key := canonicalIPKey(record.Group)
		if _, ok := seen[key]; ok {
			continue
		}
		seen[key] = struct{}{}
		groups = append(groups, record.Group)
	}
	return groups
}

// SubscriptionEntries returns the number of group records plus source entries.
// It is useful for state-exhaustion quotas.
func (r *Report) SubscriptionEntries() int {
	total := len(r.Records)
	for _, record := range r.Records {
		total += len(record.Sources)
	}
	return total
}

// ParseMembershipReport parses an AMT Membership Update payload. The payload
// is normally a complete IPv4/IPv6 datagram containing IGMPv3 or MLDv2; raw
// IGMPv3/MLDv2 messages are also accepted for convenience and testing.
//
// The parser enforces every record length and requires the final record to end
// exactly at the message boundary.
func ParseMembershipReport(payload []byte) (*Report, error) {
	if len(payload) == 0 {
		return nil, fmt.Errorf("%w: empty report", ErrMalformedReport)
	}

	if payload[0]>>4 == 4 && len(payload) >= 20 {
		return parseIPv4EncapsulatedReport(payload)
	}
	if payload[0]>>4 == 6 && len(payload) >= 40 {
		return parseIPv6EncapsulatedReport(payload)
	}

	switch payload[0] {
	case IGMPv3ReportType:
		return parseIGMPv3Report(payload, false)
	case MLDv2ReportType:
		return parseMLDv2Report(payload, nil)
	default:
		return nil, fmt.Errorf("%w: unsupported report type 0x%02x", ErrMalformedReport, payload[0])
	}
}

// ErrMalformedReport indicates a truncated, overlong or inconsistent report.
var ErrMalformedReport = errors.New("amt: malformed IGMPv3/MLDv2 report")

func parseIPv4EncapsulatedReport(packet []byte) (*Report, error) {
	headerLength := int(packet[0]&0x0f) * 4
	if headerLength < 20 || headerLength > len(packet) {
		return nil, fmt.Errorf("%w: invalid IPv4 IHL", ErrMalformedReport)
	}
	totalLength := int(binary.BigEndian.Uint16(packet[2:4]))
	if totalLength < headerLength+igmpV3HeaderSize || totalLength != len(packet) {
		return nil, fmt.Errorf("%w: IPv4 total length %d does not match datagram %d", ErrMalformedReport, totalLength, len(packet))
	}
	if packet[9] != 2 {
		return nil, fmt.Errorf("%w: IPv4 protocol %d is not IGMP", ErrMalformedReport, packet[9])
	}
	igmp := packet[headerLength:totalLength]
	report, err := parseIGMPv3Report(igmp, true)
	if err != nil {
		return nil, err
	}
	report.ChecksumValid = checksum16(igmp) == 0
	report.Checksum = binary.BigEndian.Uint16(igmp[2:4])
	return report, nil
}

func parseIPv6EncapsulatedReport(packet []byte) (*Report, error) {
	payloadLength := int(binary.BigEndian.Uint16(packet[4:6]))
	if payloadLength < mldV2HeaderSize || 40+payloadLength != len(packet) {
		return nil, fmt.Errorf("%w: IPv6 payload length %d does not match datagram %d", ErrMalformedReport, payloadLength, len(packet))
	}
	if packet[6] != 58 {
		return nil, fmt.Errorf("%w: IPv6 next header %d is not ICMPv6", ErrMalformedReport, packet[6])
	}
	mld := packet[40 : 40+payloadLength]
	report, err := parseMLDv2Report(mld, packet)
	if err != nil {
		return nil, err
	}
	report.ChecksumValid = verifyMLDv2Checksum(packet, mld)
	return report, nil
}

func parseIGMPv3Report(b []byte, fromIP bool) (*Report, error) {
	if len(b) < igmpV3HeaderSize {
		return nil, fmt.Errorf("%w: IGMPv3 report shorter than 8 bytes", ErrMalformedReport)
	}
	if b[0] != IGMPv3ReportType {
		return nil, fmt.Errorf("%w: expected IGMPv3 report 0x22, got 0x%02x", ErrMalformedReport, b[0])
	}
	count := int(binary.BigEndian.Uint16(b[6:8]))
	report := &Report{
		Family:      ReportIGMPv3,
		MessageType: b[0],
		Checksum:    binary.BigEndian.Uint16(b[2:4]),
		Raw:         append([]byte(nil), b...),
		Records:     make([]GroupRecord, 0, count),
	}
	if !fromIP {
		report.ChecksumValid = checksum16(b) == 0
	}

	offset := igmpV3HeaderSize
	for recordIndex := 0; recordIndex < count; recordIndex++ {
		record, next, err := parseIGMPv3Record(b, offset)
		if err != nil {
			return nil, fmt.Errorf("record %d: %w", recordIndex, err)
		}
		report.Records = append(report.Records, record)
		offset = next
	}
	if offset != len(b) {
		return nil, fmt.Errorf("%w: %d trailing bytes after %d records", ErrMalformedReport, len(b)-offset, count)
	}
	return report, nil
}

func parseIGMPv3Record(b []byte, offset int) (GroupRecord, int, error) {
	if offset+igmpRecordBase > len(b) {
		return GroupRecord{}, offset, fmt.Errorf("%w: truncated IGMPv3 record header", ErrMalformedReport)
	}
	record := GroupRecord{
		RecordType:    b[offset],
		AuxDataLength: int(b[offset+1]) * 4,
		Group:         net.IP(append([]byte(nil), b[offset+4:offset+8]...)),
	}
	sourceCount := int(binary.BigEndian.Uint16(b[offset+2 : offset+4]))
	next := offset + igmpRecordBase

	if sourceCount > (len(b)-next)/net.IPv4len {
		return GroupRecord{}, offset, fmt.Errorf("%w: IGMPv3 source list exceeds message", ErrMalformedReport)
	}
	record.Sources = make([]net.IP, sourceCount)
	for i := 0; i < sourceCount; i++ {
		record.Sources[i] = net.IP(append([]byte(nil), b[next:next+net.IPv4len]...))
		next += net.IPv4len
	}
	if record.AuxDataLength > len(b)-next {
		return GroupRecord{}, offset, fmt.Errorf("%w: IGMPv3 auxiliary data exceeds message", ErrMalformedReport)
	}
	record.AuxData = append([]byte(nil), b[next:next+record.AuxDataLength]...)
	next += record.AuxDataLength
	return record, next, nil
}

func parseMLDv2Report(b []byte, ip6Packet []byte) (*Report, error) {
	if len(b) < mldV2HeaderSize {
		return nil, fmt.Errorf("%w: MLDv2 report shorter than 8 bytes", ErrMalformedReport)
	}
	if b[0] != MLDv2ReportType {
		return nil, fmt.Errorf("%w: expected MLDv2 report 0x8f, got 0x%02x", ErrMalformedReport, b[0])
	}
	count := int(binary.BigEndian.Uint16(b[6:8]))
	report := &Report{
		Family:      ReportMLDv2,
		MessageType: b[0],
		Checksum:    binary.BigEndian.Uint16(b[2:4]),
		Raw:         append([]byte(nil), b...),
		Records:     make([]GroupRecord, 0, count),
	}
	if ip6Packet == nil {
		report.ChecksumValid = false
	}

	offset := mldV2HeaderSize
	for recordIndex := 0; recordIndex < count; recordIndex++ {
		record, next, err := parseMLDv2Record(b, offset)
		if err != nil {
			return nil, fmt.Errorf("record %d: %w", recordIndex, err)
		}
		report.Records = append(report.Records, record)
		offset = next
	}
	if offset != len(b) {
		return nil, fmt.Errorf("%w: %d trailing bytes after %d records", ErrMalformedReport, len(b)-offset, count)
	}
	return report, nil
}

func parseMLDv2Record(b []byte, offset int) (GroupRecord, int, error) {
	if offset+mldRecordBase > len(b) {
		return GroupRecord{}, offset, fmt.Errorf("%w: truncated MLDv2 record header", ErrMalformedReport)
	}
	record := GroupRecord{
		RecordType:    b[offset],
		AuxDataLength: int(b[offset+1]) * 4,
		Group:         net.IP(append([]byte(nil), b[offset+4:offset+mldRecordBase]...)),
	}
	sourceCount := int(binary.BigEndian.Uint16(b[offset+2 : offset+4]))
	next := offset + mldRecordBase

	if sourceCount > (len(b)-next)/net.IPv6len {
		return GroupRecord{}, offset, fmt.Errorf("%w: MLDv2 source list exceeds message", ErrMalformedReport)
	}
	record.Sources = make([]net.IP, sourceCount)
	for i := 0; i < sourceCount; i++ {
		record.Sources[i] = net.IP(append([]byte(nil), b[next:next+net.IPv6len]...))
		next += net.IPv6len
	}
	if record.AuxDataLength > len(b)-next {
		return GroupRecord{}, offset, fmt.Errorf("%w: MLDv2 auxiliary data exceeds message", ErrMalformedReport)
	}
	record.AuxData = append([]byte(nil), b[next:next+record.AuxDataLength]...)
	next += record.AuxDataLength
	return record, next, nil
}

func checksum16(data []byte) uint16 {
	sum := 0
	for i := 0; i+1 < len(data); i += 2 {
		sum += int(data[i])<<8 | int(data[i+1])
	}
	if len(data)%2 == 1 {
		sum += int(data[len(data)-1]) << 8
	}
	for sum>>16 != 0 {
		sum = sum&0xffff + sum>>16
	}
	return ^uint16(sum)
}

func verifyMLDv2Checksum(ip6, mld []byte) bool {
	if len(ip6) < 40 {
		return false
	}
	pseudo := make([]byte, 0, 40+len(mld))
	pseudo = append(pseudo, ip6[8:24]...)
	pseudo = append(pseudo, ip6[24:40]...)
	var length [4]byte
	binary.BigEndian.PutUint32(length[:], uint32(len(mld)))
	pseudo = append(pseudo, length[:]...)
	pseudo = append(pseudo, 0, 0, 0, 58)
	pseudo = append(pseudo, mld...)
	return checksum16(pseudo) == 0
}

func canonicalIPKey(ip net.IP) string {
	if v4 := ip.To4(); v4 != nil {
		return "4:" + net.IP(v4).String()
	}
	if ip == nil {
		return "invalid"
	}
	return "6:" + ip.To16().String()
}

// RecordSpec is a convenient input for report builders.
type RecordSpec struct {
	Type    byte
	Group   net.IP
	Sources []net.IP
	AuxData []byte
}

// BuildIGMPv3Report builds a raw IGMPv3 Membership Report with checksum.
func BuildIGMPv3Report(records []RecordSpec) ([]byte, error) {
	body, err := buildGMPRecords(records, false)
	if err != nil {
		return nil, err
	}
	msg := make([]byte, igmpV3HeaderSize+len(body))
	msg[0] = IGMPv3ReportType
	binary.BigEndian.PutUint16(msg[6:8], uint16(len(records)))
	copy(msg[igmpV3HeaderSize:], body)
	binary.BigEndian.PutUint16(msg[2:4], checksum16(msg))
	return msg, nil
}

// BuildMLDv2Report builds a raw MLDv2 report. The ICMPv6 checksum cannot be
// finalized without the IPv6 pseudo-header; use BuildMLDv2ReportPacket for a
// complete encapsulated datagram.
func BuildMLDv2Report(records []RecordSpec) ([]byte, error) {
	body, err := buildGMPRecords(records, true)
	if err != nil {
		return nil, err
	}
	msg := make([]byte, mldV2HeaderSize+len(body))
	msg[0] = MLDv2ReportType
	binary.BigEndian.PutUint16(msg[6:8], uint16(len(records)))
	copy(msg[mldV2HeaderSize:], body)
	return msg, nil
}

func buildGMPRecords(records []RecordSpec, ipv6 bool) ([]byte, error) {
	addressLen := net.IPv4len
	recordBase := igmpRecordBase
	if ipv6 {
		addressLen = net.IPv6len
		recordBase = mldRecordBase
	}
	var body []byte
	for i, record := range records {
		if len(record.AuxData)%4 != 0 {
			return nil, fmt.Errorf("record %d: auxiliary data must be 4-byte aligned", i)
		}
		auxWords := len(record.AuxData) / 4
		if auxWords > 0xff {
			return nil, fmt.Errorf("record %d: auxiliary data too long", i)
		}
		if len(record.Sources) > 0xffff {
			return nil, fmt.Errorf("record %d: too many sources", i)
		}
		group, err := requiredIPBytes(record.Group, ipv6)
		if err != nil {
			return nil, fmt.Errorf("record %d: %w", i, err)
		}
		rec := make([]byte, recordBase+addressLen*len(record.Sources)+len(record.AuxData))
		rec[0] = record.Type
		rec[1] = byte(auxWords)
		binary.BigEndian.PutUint16(rec[2:4], uint16(len(record.Sources)))
		copy(rec[4:recordBase], group)
		offset := recordBase
		for _, source := range record.Sources {
			bytes, err := requiredIPBytes(source, ipv6)
			if err != nil {
				return nil, fmt.Errorf("record %d source: %w", i, err)
			}
			copy(rec[offset:offset+addressLen], bytes)
			offset += addressLen
		}
		copy(rec[offset:], record.AuxData)
		body = append(body, rec...)
	}
	return body, nil
}

func requiredIPBytes(ip net.IP, ipv6 bool) ([]byte, error) {
	if ipv6 {
		if v4 := ip.To4(); v4 != nil {
			return nil, errors.New("IPv6 record requires IPv6 address")
		}
		if ip == nil {
			return nil, errors.New("nil IP address")
		}
		return ip.To16(), nil
	}
	v4 := ip.To4()
	if v4 == nil {
		return nil, errors.New("IGMP record requires IPv4 address")
	}
	return append([]byte(nil), v4...), nil
}

// WrapIPv4 wraps a protocol message in a complete IPv4 datagram.
func WrapIPv4(payload []byte, protocol byte, source, destination net.IP, ttl byte) ([]byte, error) {
	src, err := requiredIPBytes(source, false)
	if err != nil {
		return nil, fmt.Errorf("IPv4 source: %w", err)
	}
	dst, err := requiredIPBytes(destination, false)
	if err != nil {
		return nil, fmt.Errorf("IPv4 destination: %w", err)
	}
	packet := make([]byte, 20+len(payload))
	packet[0] = 0x45
	binary.BigEndian.PutUint16(packet[2:4], uint16(len(packet)))
	packet[6] = 0x40 // Don't Fragment
	packet[8] = ttl
	packet[9] = protocol
	copy(packet[12:16], src)
	copy(packet[16:20], dst)
	binary.BigEndian.PutUint16(packet[10:12], checksum16(packet[:20]))
	copy(packet[20:], payload)
	return packet, nil
}

// WrapIPv6ICMPv6 wraps an ICMPv6 message and finalizes its pseudo-header checksum.
func WrapIPv6ICMPv6(icmp []byte, source, destination net.IP, hopLimit byte) ([]byte, error) {
	src, err := requiredIPBytes(source, true)
	if err != nil {
		return nil, fmt.Errorf("IPv6 source: %w", err)
	}
	dst, err := requiredIPBytes(destination, true)
	if err != nil {
		return nil, fmt.Errorf("IPv6 destination: %w", err)
	}
	packet := make([]byte, 40+len(icmp))
	packet[0] = 0x60
	binary.BigEndian.PutUint16(packet[4:6], uint16(len(icmp)))
	packet[6] = 58
	packet[7] = hopLimit
	copy(packet[8:24], src)
	copy(packet[24:40], dst)
	copy(packet[40:], icmp)
	if len(icmp) >= 4 {
		binary.BigEndian.PutUint16(icmp[2:4], 0)
		checksum := computeMLDChecksum(packet[:40], icmp)
		binary.BigEndian.PutUint16(packet[42:44], checksum)
	}
	return packet, nil
}

func computeMLDChecksum(ip6Header, icmp []byte) uint16 {
	pseudo := make([]byte, 0, 40+len(icmp))
	pseudo = append(pseudo, ip6Header[8:24]...)
	pseudo = append(pseudo, ip6Header[24:40]...)
	var length [4]byte
	binary.BigEndian.PutUint32(length[:], uint32(len(icmp)))
	pseudo = append(pseudo, length[:]...)
	pseudo = append(pseudo, 0, 0, 0, 58)
	pseudo = append(pseudo, icmp...)
	return checksum16(pseudo)
}

// BuildIGMPv3GeneralQuery builds an encapsulated IPv4 IGMPv3 General Query.
func BuildIGMPv3GeneralQuery(source, destination net.IP) ([]byte, error) {
	query := make([]byte, 12)
	query[0] = 0x11
	query[1] = 10    // Max Response Code: 10 * 100 ms.
	query[10] = 0x02 // QRV=2, S=0, reserved=0.
	query[11] = 10   // QQIC.
	binary.BigEndian.PutUint16(query[2:4], checksum16(query))
	return WrapIPv4(query, 2, source, destination, 1)
}

// BuildMLDv2GeneralQuery builds an encapsulated IPv6 MLDv2 General Query.
func BuildMLDv2GeneralQuery(source, destination net.IP) ([]byte, error) {
	query := make([]byte, 32)
	query[0] = 0x82
	binary.BigEndian.PutUint16(query[4:6], 10000) // Maximum Response Code.
	query[28] = 0x02                              // QRV=2.
	query[29] = 10                                // QQIC.
	return WrapIPv6ICMPv6(query, source, destination, 1)
}

// BuildIGMPv3ReportPacket builds a complete IPv4 datagram containing an
// IGMPv3 Membership Report.
func BuildIGMPv3ReportPacket(source, destination net.IP, records []RecordSpec) ([]byte, error) {
	report, err := BuildIGMPv3Report(records)
	if err != nil {
		return nil, err
	}
	return WrapIPv4(report, 2, source, destination, 1)
}

// BuildMLDv2ReportPacket builds a complete IPv6 datagram containing an MLDv2
// Membership Report with a valid ICMPv6 checksum.
func BuildMLDv2ReportPacket(source, destination net.IP, records []RecordSpec) ([]byte, error) {
	report, err := BuildMLDv2Report(records)
	if err != nil {
		return nil, err
	}
	return WrapIPv6ICMPv6(report, source, destination, 1)
}
