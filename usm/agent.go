package usm

import (
	"bytes"
	"fmt"
	"sync"
)

// User is a configured USM user and its localized keys.
type User struct {
	Name    string
	AuthKey []byte
	PrivKey []byte
	Level   SecurityLevel
	Privacy PrivacyProtocol
}

// Stats contains the USM counters maintained by an authoritative agent.
type Stats struct {
	UnsupportedSecLevels uint64
	NotInTimeWindows     uint64
	UnknownUserNames     uint64
	UnknownEngineIDs     uint64
	WrongDigests         uint64
	DecryptionErrors     uint64
	Replays              uint64
	Accepted             uint64
}

// Result is the outcome of processing one complete USM message.
type Result struct {
	Accepted   bool
	Failure    string
	Err        error
	Report     *Report
	ReportWire []byte
	Message    *Message
	User       *User
	PlainPDU   []byte
}

// Agent is an authoritative SNMPv3 USM control-plane engine.
type Agent struct {
	mu           sync.Mutex
	window       *AuthoritativeWindow
	users        map[string]*User
	stats        Stats
	replay       *ReplayCache
	StrictReplay bool
}

func NewAgent(engineID []byte, boots uint32, clock Clock) *Agent {
	if clock == nil {
		clock = NewManualClock(0)
	}
	return &Agent{
		window: NewAuthoritativeWindow(engineID, boots, clock),
		users:  make(map[string]*User),
		replay: NewReplayCache(TimeWindowSeconds),
	}
}

func (a *Agent) EngineID() []byte {
	return a.window.EngineID()
}

func (a *Agent) CurrentTiming() Timing {
	return a.window.Current()
}

func (a *Agent) Window() *AuthoritativeWindow {
	return a.window
}

func (a *Agent) AddUser(user *User) {
	if user == nil {
		return
	}
	if user.Privacy == nil && user.Level.Private() {
		user.Privacy = &AES128Privacy{}
	}
	a.mu.Lock()
	a.users[user.Name] = user
	a.mu.Unlock()
}

// AddPasswordUser derives the RFC 3414/RFC 7860 SHA-256 localized key from
// password and this agent's EngineID and installs one USM user.
func (a *Agent) AddPasswordUser(name, password string, level SecurityLevel, privacy PrivacyProtocol) *User {
	engineID := a.window.EngineID()
	localizedKey := DeriveLocalizedKeySHA256(password, engineID)
	if privacy == nil && level.Private() {
		privacy = &AES128Privacy{}
	}
	user := &User{
		Name:    name,
		AuthKey: localizedKey,
		PrivKey: append([]byte(nil), localizedKey...),
		Level:   level,
		Privacy: privacy,
	}
	a.AddUser(user)
	return user
}

func (a *Agent) User(name string) *User {
	a.mu.Lock()
	defer a.mu.Unlock()
	return a.users[name]
}

func (a *Agent) StatsSnapshot() Stats {
	a.mu.Lock()
	defer a.mu.Unlock()
	stats := a.stats
	stats.NotInTimeWindows = a.window.Count()
	return stats
}

// Reconfigure clears the max-boots latch after manual reconfiguration.
func (a *Agent) Reconfigure(engineID []byte, boots uint32) error {
	a.mu.Lock()
	defer a.mu.Unlock()
	if err := a.window.Reconfigure(engineID, boots); err != nil {
		return err
	}
	a.replay = NewReplayCache(TimeWindowSeconds)
	return nil
}

// HandleWire validates and processes one complete SNMPv3 wire message.
func (a *Agent) HandleWire(wire []byte) (*Result, error) {
	a.mu.Lock()
	defer a.mu.Unlock()
	return a.handleLocked(wire)
}

func (a *Agent) handleLocked(wire []byte) (*Result, error) {
	message, err := ParseMessage(wire)
	if err != nil {
		return &Result{Failure: ReasonInvalidMessage, Err: err}, err
	}

	security := message.Security
	result := &Result{Message: message}
	engineID := a.window.EngineID()

	if len(security.AuthoritativeEngineID) == 0 ||
		!bytes.Equal(security.AuthoritativeEngineID, engineID) {
		a.stats.UnknownEngineIDs++
		report := &Report{
			Kind:     ReasonUnknownEngineID,
			OID:      OIDUsmStatsUnknownEngineIDs,
			Counter:  a.stats.UnknownEngineIDs,
			EngineID: append([]byte(nil), engineID...),
			Local:    a.window.Current(),
			Received: security.Timing(),
		}
		result.Report = report
		result.Failure = ReasonUnknownEngineID
		result.ReportWire, err = a.buildReportLocked(report, security.UserName, nil, LevelNoAuthNoPriv, message.MessageID)
		if err != nil {
			return nil, err
		}
		return result, nil
	}

	user := a.users[security.UserName]
	if user == nil {
		a.stats.UnknownUserNames++
		report := &Report{
			Kind:     ReasonUnknownUserName,
			OID:      OIDUsmStatsUnknownUserNames,
			Counter:  a.stats.UnknownUserNames,
			EngineID: append([]byte(nil), engineID...),
			Local:    a.window.Current(),
			Received: security.Timing(),
		}
		result.Report = report
		result.Failure = ReasonUnknownUserName
		result.ReportWire, err = a.buildReportLocked(report, security.UserName, nil, LevelNoAuthNoPriv, message.MessageID)
		if err != nil {
			return nil, err
		}
		return result, nil
	}

	level, err := LevelFromFlags(message.Flags)
	if err != nil {
		return nil, err
	}
	if !levelAllowed(user.Level, level) {
		a.stats.UnsupportedSecLevels++
		report := &Report{
			Kind:     ReasonUnsupportedLevel,
			OID:      OIDUsmStatsUnsupportedSecLevels,
			Counter:  a.stats.UnsupportedSecLevels,
			EngineID: append([]byte(nil), engineID...),
			Local:    a.window.Current(),
			Received: security.Timing(),
		}
		result.Report = report
		result.Failure = ReasonUnsupportedLevel
		return result, nil
	}

	if level.Authenticated() {
		if err := VerifyWire(wire, user.AuthKey); err != nil {
			a.stats.WrongDigests++
			report := &Report{
				Kind:     ReasonWrongDigest,
				OID:      OIDUsmStatsWrongDigests,
				Counter:  a.stats.WrongDigests,
				EngineID: append([]byte(nil), engineID...),
				Local:    a.window.Current(),
				Received: security.Timing(),
			}
			result.Report = report
			result.Failure = ReasonWrongDigest
			result.Err = err
			return result, nil
		}
	}

	if level.Private() {
		if !message.Encrypted {
			return nil, fmt.Errorf("%w: authPriv message has no encrypted PDU", ErrInvalidMessage)
		}
		if user.Privacy == nil || len(user.PrivKey) == 0 {
			a.stats.DecryptionErrors++
			result.Failure = ReasonDecryptionError
			result.Err = ErrPrivacyParameter
			return result, nil
		}
		plaintext, decryptErr := user.Privacy.Decrypt(
			user.PrivKey,
			message.EncryptedPDU,
			security.PrivacyParameters,
			security.Timing(),
		)
		if decryptErr != nil {
			a.stats.DecryptionErrors++
			report := &Report{
				Kind:     ReasonDecryptionError,
				OID:      OIDUsmStatsDecryptionErrors,
				Counter:  a.stats.DecryptionErrors,
				EngineID: append([]byte(nil), engineID...),
				Local:    a.window.Current(),
				Received: security.Timing(),
			}
			result.Report = report
			result.Failure = ReasonDecryptionError
			result.Err = decryptErr
			return result, nil
		}
		result.PlainPDU = plaintext
	}

	if level.Authenticated() {
		timeReport := a.window.Check(security.Timing())
		if timeReport != nil {
			result.Report = timeReport
			result.Failure = ReasonNotInTimeWindow
			result.Err = fmt.Errorf("%s at boots=%d time=%d", timeReport.Kind, security.AuthoritativeEngineBoots, security.AuthoritativeEngineTime)
			result.ReportWire, err = a.buildReportLocked(
				timeReport,
				security.UserName,
				user,
				LevelAuthNoPriv,
				message.MessageID,
			)
			if err != nil {
				return nil, err
			}
			return result, nil
		}
	}

	if a.StrictReplay {
		fingerprint := Fingerprint(wire)
		if a.replay.CheckOrAdd(fingerprint, a.window.Current().Time) {
			a.stats.Replays++
			result.Failure = ReasonReplay
			result.Err = ErrReplay
			return result, nil
		}
	}

	a.stats.Accepted++
	result.Accepted = true
	result.User = user
	if result.PlainPDU == nil {
		result.PlainPDU = message.PlainScopedPDU
	}
	return result, nil
}

func (a *Agent) buildReportLocked(report *Report, userName string, user *User, level SecurityLevel, requestID int) ([]byte, error) {
	current := a.window.Current()
	reportPDU, err := EncodeReport(requestID, []VarBind{{
		OID:   report.OID,
		Value: Counter32(report.Counter),
	}})
	if err != nil {
		return nil, err
	}
	scopedPDU := EncodeScopedPDU(a.window.EngineID(), nil, reportPDU)
	message := &Message{
		Version:       3,
		MessageID:     requestID,
		MaxSize:       65507,
		Flags:         Flags(level, true),
		SecurityModel: USMSecurityModel,
		Security: SecurityParameters{
			AuthoritativeEngineID:    a.window.EngineID(),
			AuthoritativeEngineBoots: current.Boots,
			AuthoritativeEngineTime:  current.Time,
			UserName:                 userName,
		},
		PlainScopedPDU: scopedPDU,
	}
	if level.Authenticated() {
		if user == nil || len(user.AuthKey) == 0 {
			return nil, fmt.Errorf("%w: cannot sign report for %q", ErrInvalidConfiguration, userName)
		}
		return message.MarshalSigned(user.AuthKey)
	}
	return message.Marshal()
}
