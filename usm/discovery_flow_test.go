package usm

import (
	"bytes"
	"testing"
)

const testSystemDescrOID = "1.3.6.1.2.1.1.1.0"

func newFlowAgent(t *testing.T, clock *ManualClock) (*Agent, []byte, []byte) {
	t.Helper()
	engineID := []byte{0x80, 0x00, 0x1f, 0x88, 0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07}
	agent := NewAgent(engineID, 3, clock)
	authKey := DeriveLocalizedKeySHA256("maplesyrup", engineID)
	privKey := append([]byte(nil), authKey...)
	agent.AddUser(&User{
		Name:    "ops",
		AuthKey: authKey,
		PrivKey: privKey,
		Level:   LevelAuthPriv,
		Privacy: &AES128Privacy{},
	})
	return agent, engineID, authKey
}

func buildReadyAuthNoPrivWire(t *testing.T, messageID int, engineID []byte, timing Timing, userName string, authKey []byte) []byte {
	t.Helper()
	pdu, err := EncodeGetRequest(messageID, testSystemDescrOID)
	if err != nil {
		t.Fatalf("encode ready GetRequest: %v", err)
	}
	scopedPDU := EncodeScopedPDU(engineID, nil, pdu)
	message := &Message{
		Version:       3,
		MessageID:     messageID,
		MaxSize:       65507,
		Flags:         Flags(LevelAuthNoPriv, true),
		SecurityModel: USMSecurityModel,
		Security: SecurityParameters{
			AuthoritativeEngineID:    append([]byte(nil), engineID...),
			AuthoritativeEngineBoots: timing.Boots,
			AuthoritativeEngineTime:  timing.Time,
			UserName:                 userName,
			AuthenticationParameters: make([]byte, AuthDigestSize),
		},
		PlainScopedPDU: scopedPDU,
	}
	wire, err := message.MarshalSigned(authKey)
	if err != nil {
		t.Fatalf("marshal ready authenticated message: %v", err)
	}
	return wire
}

func TestDiscoveryTimeSyncAuthPrivAndExpiredReplay(t *testing.T) {
	clock := NewManualClock(1000)
	agent, engineID, authKey := newFlowAgent(t, clock)
	client := NewDiscoveryClient("ops", authKey, clock)

	discoveryRequest, err := client.BuildEngineIDRequest(101)
	if err != nil {
		t.Fatalf("build discovery request: %v", err)
	}
	discoveryResult, err := agent.HandleWire(discoveryRequest)
	if err != nil {
		t.Fatalf("handle discovery request: %v", err)
	}
	if discoveryResult.Accepted || discoveryResult.Report == nil {
		t.Fatalf("discovery should return report, got %+v", discoveryResult)
	}
	if discoveryResult.Report.OID != OIDUsmStatsUnknownEngineIDs || discoveryResult.Report.Counter != 1 {
		t.Fatalf("unexpected discovery report: %+v", discoveryResult.Report)
	}
	if !bytes.Equal(discoveryResult.Report.EngineID, engineID) {
		t.Fatal("discovery report did not carry local EngineID")
	}
	discoveryInfo, err := ParseReportMessage(discoveryResult.ReportWire)
	if err != nil {
		t.Fatalf("parse discovery report wire: %v", err)
	}
	if discoveryInfo.ReportOID != OIDUsmStatsUnknownEngineIDs || discoveryInfo.Counter != 1 || discoveryInfo.RequestID != 101 {
		t.Fatalf("unexpected discovery report info: %+v", discoveryInfo)
	}
	if _, err := client.LearnEngineID(discoveryResult.ReportWire); err != nil {
		t.Fatalf("learn EngineID: %v", err)
	}
	if !bytes.Equal(client.EngineID, engineID) {
		t.Fatalf("client EngineID = %x, want %x", client.EngineID, engineID)
	}

	syncRequest, err := client.BuildTimeSyncRequest(102)
	if err != nil {
		t.Fatalf("build time sync request: %v", err)
	}
	syncResult, err := agent.HandleWire(syncRequest)
	if err != nil {
		t.Fatalf("handle time sync request: %v", err)
	}
	if syncResult.Accepted || syncResult.Report == nil {
		t.Fatalf("initial zero timing should produce time-window report: %+v", syncResult)
	}
	if syncResult.Report.OID != OIDUsmStatsNotInTimeWindows || syncResult.Report.Counter != 1 {
		t.Fatalf("unexpected sync report: %+v", syncResult.Report)
	}
	if syncResult.Report.Kind != ViolationBootsBehind {
		t.Fatalf("zero boots sync probe should be boots-behind, got %q", syncResult.Report.Kind)
	}
	if err := VerifyWire(syncResult.ReportWire, authKey); err != nil {
		t.Fatalf("signed time sync report failed verification: %v", err)
	}
	syncInfo, syncReport, violation := client.HandleTimeSyncReport(syncResult.ReportWire)
	if err != nil {
		t.Fatalf("client handle sync report: %v", err)
	}
	if violation != nil {
		t.Fatalf("valid sync report violated window: %+v", violation)
	}
	if syncInfo.Counter != 1 || syncReport.OID != OIDUsmStatsNotInTimeWindows {
		t.Fatalf("client extracted wrong sync report: info=%+v report=%+v", syncInfo, syncReport)
	}
	if got := client.Sync.Snapshot(); got != (Timing{Boots: 3, Time: 1000}) {
		t.Fatalf("synced timing = %+v", got)
	}

	clock.Advance(5)
	readyTiming := client.ReadyTiming()
	if readyTiming != (Timing{Boots: 3, Time: 1005}) {
		t.Fatalf("ready timing = %+v, want {3 1005}", readyTiming)
	}
	readyWire := buildReadyAuthNoPrivWire(t, 103, engineID, readyTiming, "ops", authKey)
	readyResult, err := agent.HandleWire(readyWire)
	if err != nil {
		t.Fatalf("handle ready authNoPriv request: %v", err)
	}
	if !readyResult.Accepted || readyResult.User == nil || readyResult.User.Name != "ops" {
		t.Fatalf("ready authenticated request was not accepted: %+v", readyResult)
	}
	stats := agent.StatsSnapshot()
	if stats.Accepted != 1 || stats.UnknownEngineIDs != 1 || stats.NotInTimeWindows != 1 {
		t.Fatalf("unexpected stats after authNoPriv exchange: %+v", stats)
	}

	pdu, err := EncodeGetRequest(104, testSystemDescrOID)
	if err != nil {
		t.Fatalf("encode authPriv PDU: %v", err)
	}
	plainScoped := EncodeScopedPDU(engineID, nil, pdu)
	privacy := &AES128Privacy{Salt: []byte{9, 8, 7, 6, 5, 4, 3, 2}}
	ciphertext, privacyParameters, err := privacy.Encrypt(authKey, plainScoped, readyTiming)
	if err != nil {
		t.Fatalf("encrypt authPriv ScopedPDU: %v", err)
	}
	privMessage := &Message{
		Version:       3,
		MessageID:     104,
		MaxSize:       65507,
		Flags:         Flags(LevelAuthPriv, true),
		SecurityModel: USMSecurityModel,
		Security: SecurityParameters{
			AuthoritativeEngineID:    append([]byte(nil), engineID...),
			AuthoritativeEngineBoots: readyTiming.Boots,
			AuthoritativeEngineTime:  readyTiming.Time,
			UserName:                 "ops",
			AuthenticationParameters: make([]byte, AuthDigestSize),
			PrivacyParameters:        privacyParameters,
		},
		Encrypted:    true,
		EncryptedPDU: ciphertext,
	}
	privWire, err := privMessage.MarshalSigned(authKey)
	if err != nil {
		t.Fatalf("marshal authPriv message: %v", err)
	}
	privResult, err := agent.HandleWire(privWire)
	if err != nil {
		t.Fatalf("handle authPriv request: %v", err)
	}
	if !privResult.Accepted {
		t.Fatalf("authPriv request rejected: failure=%s err=%v report=%+v", privResult.Failure, privResult.Err, privResult.Report)
	}
	if !bytes.Equal(privResult.PlainPDU, plainScoped) {
		t.Fatal("decrypted authPriv ScopedPDU does not match plaintext")
	}
	_, _, decodedPDU, err := ParseScopedPDU(privResult.PlainPDU)
	if err != nil {
		t.Fatalf("parse decrypted ScopedPDU: %v", err)
	}
	if decodedPDU[0] != TagGetRequest {
		t.Fatalf("decrypted PDU tag = 0x%02x, want 0x%02x", decodedPDU[0], TagGetRequest)
	}

	clock.Advance(151)
	replayResult, err := agent.HandleWire(readyWire)
	if err != nil {
		t.Fatalf("handle replayed wire: %v", err)
	}
	if replayResult.Accepted {
		t.Fatal("expired replayed authenticated message was accepted")
	}
	if replayResult.Report == nil || replayResult.Report.OID != OIDUsmStatsNotInTimeWindows || replayResult.Report.Counter != 2 {
		t.Fatalf("replay did not produce exact NotInTimeWindows report: %+v", replayResult.Report)
	}
	if replayResult.Report.Kind != ViolationClockDrift {
		t.Fatalf("replay kind = %q, want %q", replayResult.Report.Kind, ViolationClockDrift)
	}
	stats = agent.StatsSnapshot()
	if stats.NotInTimeWindows != 2 || stats.Accepted != 2 {
		t.Fatalf("stats after replay: %+v", stats)
	}

	tamperedWire := append([]byte(nil), privWire...)
	tamperedWire[len(tamperedWire)-1] ^= 0x80
	tamperedResult, err := agent.HandleWire(tamperedWire)
	if err != nil {
		t.Fatalf("handle tampered wire returned transport error: %v", err)
	}
	if tamperedResult.Failure != ReasonWrongDigest || tamperedResult.Report == nil ||
		tamperedResult.Report.OID != OIDUsmStatsWrongDigests {
		t.Fatalf("tampered message should yield WrongDigests, got %+v", tamperedResult)
	}
	stats = agent.StatsSnapshot()
	if stats.WrongDigests != 1 || stats.NotInTimeWindows != 2 || stats.Accepted != 2 {
		t.Fatalf("tamper changed security counters unexpectedly: %+v", stats)
	}
}

func TestAgentStrictReplayCacheBlocksIdenticalImmediateReplay(t *testing.T) {
	clock := NewManualClock(2000)
	agent, engineID, authKey := newFlowAgent(t, clock)
	agent.StrictReplay = true
	timing := Timing{Boots: 3, Time: 2000}
	wire := buildReadyAuthNoPrivWire(t, 201, engineID, timing, "ops", authKey)

	first, err := agent.HandleWire(wire)
	if err != nil || !first.Accepted {
		t.Fatalf("first message failed: err=%v result=%+v", err, first)
	}
	second, err := agent.HandleWire(wire)
	if err != nil {
		t.Fatalf("replay handling returned error: %v", err)
	}
	if second.Accepted || second.Failure != ReasonReplay || second.Err != ErrReplay {
		t.Fatalf("identical replay should be blocked by cache: %+v", second)
	}
	stats := agent.StatsSnapshot()
	if stats.Accepted != 1 || stats.Replays != 1 {
		t.Fatalf("replay stats = %+v", stats)
	}

	cache := NewReplayCache(TimeWindowSeconds)
	fingerprint := Fingerprint(wire)
	if cache.CheckOrAdd(fingerprint, 2000) {
		t.Fatal("first cache insertion reported replay")
	}
	if !cache.CheckOrAdd(fingerprint, 2001) {
		t.Fatal("second identical fingerprint was not detected")
	}
	if cache.CheckOrAdd(fingerprint, 2151) {
		t.Fatal("expired cache entry should be swept before reinsertion")
	}
}

func TestAgentMaxBootsLatchProducesReportAndReconfigureResumes(t *testing.T) {
	clock := NewManualClock(10)
	agent, engineID, authKey := newFlowAgent(t, clock)
	agent.Window().SetBoots(MaxEngineBoots)
	wire := buildReadyAuthNoPrivWire(t, 301, engineID, Timing{Boots: MaxEngineBoots, Time: 10}, "ops", authKey)

	result, err := agent.HandleWire(wire)
	if err != nil {
		t.Fatalf("handle latched message: %v", err)
	}
	if result.Accepted || result.Report == nil {
		t.Fatalf("latched engine should reject message: %+v", result)
	}
	if result.Report.OID != OIDUsmStatsNotInTimeWindows || result.Report.Kind != ViolationBootsLatched || result.Report.Counter != 1 {
		t.Fatalf("unexpected latch report: %+v", result.Report)
	}
	if err := VerifyWire(result.ReportWire, authKey); err != nil {
		t.Fatalf("latch report should still be signed by known user: %v", err)
	}

	if err := agent.Reconfigure(engineID, 1); err != nil {
		t.Fatalf("reconfigure agent: %v", err)
	}
	resumedWire := buildReadyAuthNoPrivWire(t, 302, engineID, Timing{Boots: 1, Time: 10}, "ops", authKey)
	resumed, err := agent.HandleWire(resumedWire)
	if err != nil {
		t.Fatalf("handle after reconfiguration: %v", err)
	}
	if !resumed.Accepted {
		t.Fatalf("communication did not resume after reconfiguration: %+v", resumed)
	}
}
