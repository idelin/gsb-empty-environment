package amt_test

import (
	"errors"
	"net"
	"testing"

	"formal.local/w08-1a555a571c"
)

func TestParseIGMPv3AndMLDv2ReportBoundaries(t *testing.T) {
	igmp := igmpReportPacket(t, "239.1.1.1", "239.2.2.2")
	report, err := amt.ParseMembershipReport(igmp)
	if err != nil {
		t.Fatalf("ParseMembershipReport(IGMP): %v", err)
	}
	if report.Family != amt.ReportIGMPv3 || len(report.Records) != 2 {
		t.Fatalf("unexpected IGMP report: family=%d records=%d", report.Family, len(report.Records))
	}
	if !report.ChecksumValid {
		t.Fatal("IGMP checksum did not validate")
	}
	if !report.Records[0].Group.Equal(net.ParseIP("239.1.1.1")) || len(report.Records[0].Sources) != 1 {
		t.Fatalf("bad first IGMP record: %+v", report.Records[0])
	}

	mld := mldReportPacket(t)
	mldReport, err := amt.ParseMembershipReport(mld)
	if err != nil {
		t.Fatalf("ParseMembershipReport(MLD): %v", err)
	}
	if mldReport.Family != amt.ReportMLDv2 || len(mldReport.Records) != 1 {
		t.Fatalf("unexpected MLD report: %+v", mldReport)
	}
	if !mldReport.ChecksumValid {
		t.Fatal("MLDv2 pseudo-header checksum did not validate")
	}
	if got := mldReport.Records[0].Group.To16(); got == nil || !mldReport.Records[0].Group.Equal(net.ParseIP("ff3e::1")) {
		t.Fatalf("bad MLD group: %v", mldReport.Records[0].Group)
	}
}

func TestReportBoundaryRejectsTruncationAndTrailingData(t *testing.T) {
	valid, err := amt.BuildIGMPv3Report([]amt.RecordSpec{{
		Type:  1,
		Group: net.ParseIP("239.9.9.9"),
	}})
	if err != nil {
		t.Fatal(err)
	}
	withTrailing := append(append([]byte(nil), valid...), 0x00)
	if _, err := amt.ParseMembershipReport(withTrailing); !errors.Is(err, amt.ErrMalformedReport) {
		t.Fatalf("trailing IGMP bytes error = %v", err)
	}

	truncatedRecord := []byte{0x22, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01,
		0x01, 0x00, 0x00, 0x00, 239, 1, 2}
	if _, err := amt.ParseMembershipReport(truncatedRecord); !errors.Is(err, amt.ErrMalformedReport) {
		t.Fatalf("truncated IGMP record error = %v", err)
	}

	mldValid, err := amt.BuildMLDv2Report([]amt.RecordSpec{{
		Type:  1,
		Group: net.ParseIP("ff3e::9"),
	}})
	if err != nil {
		t.Fatal(err)
	}
	mldTruncated := append([]byte(nil), mldValid[:len(mldValid)-5]...)
	if _, err := amt.ParseMembershipReport(mldTruncated); !errors.Is(err, amt.ErrMalformedReport) {
		t.Fatalf("truncated MLD record error = %v", err)
	}

	if _, err := amt.ParseMembershipReport(nil); !errors.Is(err, amt.ErrMalformedReport) {
		t.Fatalf("empty report error = %v", err)
	}
}

func TestMLDv2GeneralQueryBuilderLayout(t *testing.T) {
	packet, err := amt.BuildMLDv2GeneralQuery(
		net.ParseIP("2001:db8::1"), net.ParseIP("ff02::1"),
	)
	if err != nil {
		t.Fatal(err)
	}
	if len(packet) != 72 || packet[0]>>4 != 6 || packet[6] != 58 || packet[40] != 0x82 {
		t.Fatalf("unexpected MLDv2 query packet: len=%d first=% x", len(packet), packet[:8])
	}
}
