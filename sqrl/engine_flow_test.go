package sqrl

import (
	"crypto/ed25519"
	"errors"
	"net/http"
	"net/url"
	"sync"
	"testing"
	"time"
)

func TestFullLoginIdentAndNextHopChain(t *testing.T) {
	e := NewEngine()
	alice := mustKey(t)
	unlock := mustKey(t)
	if _, err := e.ProvisionAccount(alice.pub, unlock.pub); err != nil {
		t.Fatalf("provision: %v", err)
	}

	x := newSignedCmdTx(t, e, testIP, alice, CmdIdent, [2]string{"opt", "cps,sqrlonly"})
	out, err := x.process(t, e, testIP)
	mustOutcome(t, out, err)
	assertTIF(t, out.TIF, TIFIDMatch|TIFIPMatched) // 0x0005
	if !out.Authenticated || out.Session == nil {
		t.Fatal("ident must authenticate and grant a session")
	}
	if !out.Session.SQRLOnly || !out.Session.CPS {
		t.Fatalf("session options not propagated: %+v", out.Session)
	}
	if out.Server == "" || out.Challenge == nil || out.Challenge.Server != out.Server {
		t.Fatal("outcome must carry the next-hop server ticket")
	}

	nextTicket, err := ParseServerTicket(out.Server)
	if err != nil {
		t.Fatalf("parse next server: %v", err)
	}
	oldTicket, _ := ParseServerTicket(x.server)
	if nextTicket.Nut == oldTicket.Nut {
		t.Fatal("next-hop nut must differ from consumed nut")
	}
	if nextTicket.TIF != TIFIDMatch|TIFIPMatched {
		t.Fatalf("next ticket TIF = %s", nextTicket.TIF)
	}

	// The consumed nut must reject an immediate replay.
	_, err = x.process(t, e, testIP)
	wantSentinel(t, err, ErrNutReplay)
	wantRejectTIF(t, err, TIFCommandFailed)

	// The next-hop ticket supports a chained query transaction.
	q := &tx{server: out.Server}
	q.setClient(t, commandFields(alice, CmdQuery)...)
	q.signIDS(alice)
	qOut, qErr := q.process(t, e, testIP)
	mustOutcome(t, qOut, qErr)
	assertTIF(t, qOut.TIF, TIFIDMatch|TIFIPMatched)
	if qOut.Authenticated || qOut.Session != nil {
		t.Fatal("query must not establish a session")
	}
}

func TestNutReplayConcurrentExactlyOneConsumption(t *testing.T) {
	e := NewEngine()
	alice := mustKey(t)
	if _, err := e.ProvisionAccount(alice.pub, nil); err != nil {
		t.Fatalf("provision: %v", err)
	}
	x := newSignedCmdTx(t, e, testIP, alice, CmdIdent)

	const goroutines = 32
	var wg sync.WaitGroup
	errs := make(chan error, goroutines)
	for i := 0; i < goroutines; i++ {
		wg.Add(1)
		go func() {
			defer wg.Done()
			_, err := e.Process(x.request(testIP))
			errs <- err
		}()
	}
	wg.Wait()
	close(errs)

	success, replay, unexpected := 0, 0, 0
	for err := range errs {
		switch {
		case err == nil:
			success++
		case errors.Is(err, ErrNutReplay):
			replay++
		default:
			unexpected++
			t.Errorf("unexpected concurrent error: %v", err)
		}
	}
	if success != 1 || replay != goroutines-1 || unexpected != 0 {
		t.Fatalf("consumption counts success=%d replay=%d unexpected=%d", success, replay, unexpected)
	}
}

func TestTamperedServerAndClientBytesRejected(t *testing.T) {
	e := NewEngine()
	alice := mustKey(t)
	unlock := mustKey(t)
	if _, err := e.ProvisionAccount(alice.pub, unlock.pub); err != nil {
		t.Fatalf("provision: %v", err)
	}

	// 1) Server echo substituted with a fresh valid ticket: the IDS was
	//    computed over the original server bytes and must fail.
	otherChallenge, err := e.MintChallenge(testIP)
	if err != nil {
		t.Fatal(err)
	}
	substituted := newSignedCmdTx(t, e, testIP, alice, CmdIdent)
	substituted.server = otherChallenge.Server
	_, err = substituted.process(t, e, testIP)
	wantSentinel(t, err, ErrInvalidSignature)
	wantRejectTIF(t, err, TIFIPMatched|TIFClientFailure)
	account, _ := e.AccountByIDK(alice.pub)
	if account.Status != StatusActive {
		t.Fatalf("account mutated by rejected tamper: %s", account.Status)
	}

	// 2) Raw mutation of the echoed server string.
	mutServer := newSignedCmdTx(t, e, testIP, alice, CmdIdent)
	mutServer.server = mutateB64(mutServer.server)
	_, err = mutServer.process(t, e, testIP)
	var rejected *RejectError
	if !errors.As(err, &rejected) || !rejected.TIF.Has(TIFClientFailure) {
		t.Fatalf("mutated server rejection = %v", err)
	}

	// 3) Raw mutation of the client payload after signing.
	mutClient := newSignedCmdTx(t, e, testIP, alice, CmdIdent)
	mutClient.client = mutateB64(mutClient.client)
	_, err = mutClient.process(t, e, testIP)
	if !errors.As(err, &rejected) || !rejected.TIF.Has(TIFClientFailure) {
		t.Fatalf("mutated client rejection = %v", err)
	}
	account, _ = e.AccountByIDK(alice.pub)
	if account.Status != StatusActive {
		t.Fatalf("account mutated by rejected tamper: %s", account.Status)
	}
}

func TestIPBindingEnforcementAndUnboundNuts(t *testing.T) {
	e := NewEngine()
	alice := mustKey(t)
	if _, err := e.ProvisionAccount(alice.pub, nil); err != nil {
		t.Fatal(err)
	}

	bound := newSignedCmdTx(t, e, testIP, alice, CmdIdent)
	out, err := bound.process(t, e, testIPOther)
	wantSentinel(t, err, ErrIPMismatch)
	rejected := wantRejectTIF(t, err, TIFCommandFailed)
	if rejected.TIF.Has(TIFIPMatched) {
		t.Fatal("IP-mismatched transaction must not set IP matched flag")
	}
	if out != nil && out.TIF.Has(TIFIPMatched) {
		t.Fatal("outcome must not report IP match on mismatch")
	}

	// The mismatched attempt still atomically burns the nut.
	_, err = bound.process(t, e, testIP)
	wantSentinel(t, err, ErrNutReplay)

	// An unbound nut accepts any source IP and reports IP matched.
	unbound := mintTx(t, e, "")
	unbound.setClient(t, commandFields(alice, CmdIdent)...)
	unbound.signIDS(alice)
	out, err = unbound.process(t, e, testIPOther)
	mustOutcome(t, out, err)
	assertTIF(t, out.TIF, TIFIDMatch|TIFIPMatched)
}

func TestNutExpiry(t *testing.T) {
	clock := newFakeClock()
	e := NewEngine(
		WithSecret([]byte("expiry-test-secret-key-0123456789abcd")),
		WithNutTTL(30*time.Second),
		WithClock(clock.now),
	)
	alice := mustKey(t)
	if _, err := e.ProvisionAccount(alice.pub, nil); err != nil {
		t.Fatal(err)
	}
	x := newSignedCmdTx(t, e, testIP, alice, CmdIdent)
	clock.advance(31 * time.Second)

	_, err := x.process(t, e, testIP)
	wantSentinel(t, err, ErrNutExpired)
	wantRejectTIF(t, err, TIFCommandFailed)

	// Expired nuts are also one-time: the retry is reported as replay.
	_, err = x.process(t, e, testIP)
	wantSentinel(t, err, ErrNutReplay)
}

func TestDisableBlockedLoginAndURSGatedEnable(t *testing.T) {
	e := NewEngine()
	alice := mustKey(t)
	unlock := mustKey(t)
	if _, err := e.ProvisionAccount(alice.pub, unlock.pub); err != nil {
		t.Fatal(err)
	}

	// Disable with only the identity signature.
	disable := newSignedCmdTx(t, e, testIP, alice, CmdDisable)
	out, err := disable.process(t, e, testIP)
	mustOutcome(t, out, err)
	assertTIF(t, out.TIF, TIFIDMatch|TIFIPMatched|TIFSQRLDisabled) // 0x0D
	if out.Account == nil || out.Account.Status != StatusDisabled {
		t.Fatalf("account after disable = %+v", out.Account)
	}

	// Login against a disabled account is refused with the precise TIF.
	blocked := newSignedCmdTx(t, e, testIP, alice, CmdIdent)
	out, err = blocked.process(t, e, testIP)
	wantSentinel(t, err, ErrAccountDisabled)
	wantRejectTIF(t, err, TIFIDMatch|TIFIPMatched|TIFSQRLDisabled|TIFCommandFailed) // 0x4D
	if out.Authenticated {
		t.Fatal("disabled account must not authenticate")
	}
	if account, _ := e.AccountByIDK(alice.pub); account.Status != StatusDisabled {
		t.Fatal("account state must remain disabled after failed login")
	}

	// Enable without URS is rejected and state stays disabled.
	noURS := newSignedCmdTx(t, e, testIP, alice, CmdEnable)
	_, err = noURS.process(t, e, testIP)
	wantSentinel(t, err, ErrURSMissing)
	wantRejectTIF(t, err, TIFIPMatched|TIFCommandFailed) // 0x44

	// Enable with a malformed/zero URS is rejected.
	badURS := newSignedCmdTx(t, e, testIP, alice, CmdEnable)
	badURS.urs = sqrl64(make([]byte, ed25519.SignatureSize))
	_, err = badURS.process(t, e, testIP)
	wantSentinel(t, err, ErrInvalidURS)
	wantRejectTIF(t, err, TIFIPMatched|TIFClientFailure) // 0x84

	// Attacker supplies their own vuk in the payload and signs URS with the
	// matching private key; the engine must verify against the registered VUK.
	attacker := mustKey(t)
	fakeVUK := newSignedCmdTx(t, e, testIP, alice, CmdEnable,
		[2]string{"vuk", keyTokenOf(attacker.pub)})
	fakeVUK.signURS(attacker)
	_, err = fakeVUK.process(t, e, testIP)
	wantSentinel(t, err, ErrInvalidURS)
	wantRejectTIF(t, err, TIFIPMatched|TIFClientFailure)
	if account, _ := e.AccountByIDK(alice.pub); account.Status != StatusDisabled {
		t.Fatal("forged-vuk enable must not change state")
	}

	// Valid URS signed by the registered VUK unlocks the account.
	validEnable := newSignedCmdTx(t, e, testIP, alice, CmdEnable)
	validEnable.signURS(unlock)
	out, err = validEnable.process(t, e, testIP)
	mustOutcome(t, out, err)
	assertTIF(t, out.TIF, TIFIDMatch|TIFIPMatched) // 0x05, disabled bit clear
	if out.Account == nil || out.Account.Status != StatusActive {
		t.Fatalf("account after enable = %+v", out.Account)
	}

	// Login works again.
	login := newSignedCmdTx(t, e, testIP, alice, CmdIdent)
	out, err = login.process(t, e, testIP)
	mustOutcome(t, out, err)
	assertTIF(t, out.TIF, TIFIDMatch|TIFIPMatched)
	if !out.Authenticated {
		t.Fatal("re-enabled account must authenticate")
	}
}

func TestRemoveRequiresURSAndTombstonesIdentity(t *testing.T) {
	e := NewEngine()
	bob := mustKey(t)
	unlock := mustKey(t)
	if _, err := e.ProvisionAccount(bob.pub, unlock.pub); err != nil {
		t.Fatal(err)
	}

	noURS := newSignedCmdTx(t, e, testIP, bob, CmdRemove)
	_, err := noURS.process(t, e, testIP)
	wantSentinel(t, err, ErrURSMissing)

	wrongURS := newSignedCmdTx(t, e, testIP, bob, CmdRemove)
	intruder := mustKey(t)
	wrongURS.signURS(intruder)
	_, err = wrongURS.process(t, e, testIP)
	wantSentinel(t, err, ErrInvalidURS)
	if account, _ := e.AccountByIDK(bob.pub); account.Status != StatusActive {
		t.Fatal("failed remove must keep account active")
	}

	validRemove := newSignedCmdTx(t, e, testIP, bob, CmdRemove)
	validRemove.signURS(unlock)
	out, err := validRemove.process(t, e, testIP)
	mustOutcome(t, out, err)
	assertTIF(t, out.TIF, TIFIDMatch|TIFIPMatched)
	if out.Account == nil || out.Account.Status != StatusRemoved {
		t.Fatalf("account after remove = %+v", out.Account)
	}

	// Removed identity cannot log in.
	login := newSignedCmdTx(t, e, testIP, bob, CmdIdent)
	out, err = login.process(t, e, testIP)
	wantSentinel(t, err, ErrAccountRemoved)
	wantRejectTIF(t, err, TIFIDMatch|TIFIPMatched|TIFCommandFailed) // 0x45
	if out.Authenticated {
		t.Fatal("removed account must not authenticate")
	}

	// The tombstone prevents re-provisioning and silent re-enrollment.
	if _, err := e.ProvisionAccount(bob.pub, unlock.pub); !errors.Is(err, ErrAccountExists) {
		t.Fatalf("re-provision err = %v, want ErrAccountExists", err)
	}
	if len(e.Accounts()) != 1 {
		t.Fatalf("accounts = %d, want exactly the tombstoned one", len(e.Accounts()))
	}
}

func TestKeyRotationMigrationWithPidsOwnership(t *testing.T) {
	e := NewEngine()
	oldID := mustKey(t)
	newID := mustKey(t)
	unlock := mustKey(t)
	if _, err := e.ProvisionAccount(oldID.pub, unlock.pub); err != nil {
		t.Fatal(err)
	}

	x := mintTx(t, e, testIP)
	x.setClient(t,
		[2]string{"ver", "1"},
		[2]string{"cmd", string(CmdIdent)},
		[2]string{"opt", "suk"},
		[2]string{"idk", keyTokenOf(newID.pub)},
		[2]string{"pidk", keyTokenOf(oldID.pub)},
		[2]string{"vuk", keyTokenOf(unlock.pub)},
	)
	x.signIDS(newID)
	x.signPIDS(oldID)

	out, err := x.process(t, e, testIP)
	mustOutcome(t, out, err)
	assertTIF(t, out.TIF, TIFPreviousIDMatch|TIFIPMatched) // 0x0006
	if !out.Authenticated || out.Session == nil || !out.Session.SUKRequested {
		t.Fatalf("rotation must establish a session with options: %+v", out.Session)
	}

	account, ok := e.AccountByIDK(newID.pub)
	if !ok {
		t.Fatal("new idk must be registered as current")
	}
	if !keysEqual(account.IDK, newID.pub) {
		t.Fatal("current IDK mismatch after rotation")
	}
	if len(account.History) != 1 || !keysEqual(account.History[0], oldID.pub) {
		t.Fatalf("history = %v, want old key retained", account.History)
	}
	if !keysEqual(account.VUK, unlock.pub) || account.Status != StatusActive {
		t.Fatal("VUK and active status must survive IDK rotation")
	}

	// A follow-up login with the new key gets the ordinary ID match.
	next := newSignedCmdTx(t, e, testIP, newID, CmdIdent)
	out, err = next.process(t, e, testIP)
	mustOutcome(t, out, err)
	assertTIF(t, out.TIF, TIFIDMatch|TIFIPMatched)
	if !out.Authenticated {
		t.Fatal("new key must log in after migration")
	}

	// The rotated-away old key can no longer enroll or authenticate as current.
	retired := newSignedCmdTx(t, e, testIP, oldID, CmdIdent)
	_, err = retired.process(t, e, testIP)
	wantSentinel(t, err, ErrIdentityRetired)
	if len(e.Accounts()) != 1 {
		t.Fatal("retired key must not create a second account")
	}
}

func TestForgedPidkHijackAttemptsBlocked(t *testing.T) {
	e := NewEngine()
	victim := mustKey(t)
	victimUK := mustKey(t)
	attacker := mustKey(t)
	if _, err := e.ProvisionAccount(victim.pub, victimUK.pub); err != nil {
		t.Fatal(err)
	}

	assertVictimUntouched := func(t *testing.T) {
		t.Helper()
		account, ok := e.AccountByIDK(victim.pub)
		if !ok || !keysEqual(account.IDK, victim.pub) || !keysEqual(account.VUK, victimUK.pub) {
			t.Fatalf("victim account hijacked or altered: %+v ok=%v", account, ok)
		}
	}

	t.Run("pids signed by attacker over victim pidk", func(t *testing.T) {
		x := mintTx(t, e, testIP)
		x.setClient(t,
			[2]string{"ver", "1"}, [2]string{"cmd", "ident"},
			[2]string{"idk", keyTokenOf(attacker.pub)},
			[2]string{"pidk", keyTokenOf(victim.pub)},
		)
		x.signIDS(attacker)
		x.signPIDS(attacker) // does not match victim pidk
		_, err := x.process(t, e, testIP)
		wantSentinel(t, err, ErrInvalidPIDS)
		wantRejectTIF(t, err, TIFIPMatched|TIFClientFailure)
		assertVictimUntouched(t)
	})

	t.Run("pidk without pids", func(t *testing.T) {
		x := mintTx(t, e, testIP)
		x.setClient(t,
			[2]string{"ver", "1"}, [2]string{"cmd", "ident"},
			[2]string{"idk", keyTokenOf(attacker.pub)},
			[2]string{"pidk", keyTokenOf(victim.pub)},
		)
		x.signIDS(attacker)
		_, err := x.process(t, e, testIP)
		wantSentinel(t, err, ErrPIDSRequired)
		wantRejectTIF(t, err, TIFIPMatched|TIFClientFailure)
		assertVictimUntouched(t)
	})

	t.Run("ids forged against victim idk", func(t *testing.T) {
		x := mintTx(t, e, testIP)
		x.setClient(t,
			[2]string{"ver", "1"}, [2]string{"cmd", "ident"},
			[2]string{"idk", keyTokenOf(victim.pub)},
			[2]string{"pidk", keyTokenOf(attacker.pub)},
		)
		x.signIDS(attacker) // attacker cannot sign for victim idk
		x.signPIDS(attacker)
		_, err := x.process(t, e, testIP)
		wantSentinel(t, err, ErrInvalidSignature)
		wantRejectTIF(t, err, TIFIPMatched|TIFClientFailure)
		assertVictimUntouched(t)
	})

	t.Run("pidk unknown to server", func(t *testing.T) {
		ghost := mustKey(t)
		next := mustKey(t)
		x := mintTx(t, e, testIP)
		x.setClient(t,
			[2]string{"ver", "1"}, [2]string{"cmd", "ident"},
			[2]string{"idk", keyTokenOf(next.pub)},
			[2]string{"pidk", keyTokenOf(ghost.pub)},
		)
		x.signIDS(next)
		x.signPIDS(ghost) // cryptographically valid, but no account owns ghost
		_, err := x.process(t, e, testIP)
		wantSentinel(t, err, ErrPreviousIdentity)
		wantRejectTIF(t, err, TIFIPMatched|TIFCommandFailed)
		assertVictimUntouched(t)
	})

	t.Run("rotation target key occupied by another account", func(t *testing.T) {
		malloryOld := mustKey(t)
		malloryNew := mustKey(t)
		if _, err := e.ProvisionAccount(malloryOld.pub, nil); err != nil {
			t.Fatal(err)
		}
		rot := mintTx(t, e, testIP)
		rot.setClient(t,
			[2]string{"ver", "1"}, [2]string{"cmd", "ident"},
			[2]string{"idk", keyTokenOf(malloryNew.pub)},
			[2]string{"pidk", keyTokenOf(malloryOld.pub)},
		)
		rot.signIDS(malloryNew)
		rot.signPIDS(malloryOld)
		rotOut, rotErr := rot.process(t, e, testIP)
		mustOutcome(t, rotOut, rotErr)

		// Victim-side rotation tries to adopt Mallory's current new key.
		hijack := mintTx(t, e, testIP)
		hijack.setClient(t,
			[2]string{"ver", "1"}, [2]string{"cmd", "ident"},
			[2]string{"idk", keyTokenOf(malloryNew.pub)},
			[2]string{"pidk", keyTokenOf(victim.pub)},
		)
		hijack.signIDS(malloryNew)
		hijack.signPIDS(victim)
		_, err := hijack.process(t, e, testIP)
		wantSentinel(t, err, ErrIDKConflict)
		wantRejectTIF(t, err, TIFIPMatched|TIFCommandFailed)

		assertVictimUntouched(t)
		mallory, ok := e.AccountByIDK(malloryNew.pub)
		if !ok || !keysEqual(mallory.IDK, malloryNew.pub) {
			t.Fatal("mallory rotation state altered by conflict attempt")
		}
		if _, ok := e.AccountByIDK(malloryOld.pub); ok {
			t.Fatal("mallory old key must remain historical, not current")
		}
	})
}

func TestURSIsBoundToTransactionAndRegisteredVUK(t *testing.T) {
	e := NewEngine()
	alice := mustKey(t)
	unlock := mustKey(t)
	if _, err := e.ProvisionAccount(alice.pub, unlock.pub); err != nil {
		t.Fatal(err)
	}

	disable := newSignedCmdTx(t, e, testIP, alice, CmdDisable)
	disableOut, disableErr := disable.process(t, e, testIP)
	mustOutcome(t, disableOut, disableErr)

	first := newSignedCmdTx(t, e, testIP, alice, CmdEnable)
	first.signURS(unlock)
	firstOut, firstErr := first.process(t, e, testIP)
	mustOutcome(t, firstOut, firstErr)

	// Reusing the URS on a later transaction (different server nut bytes)
	// must fail even though the same VUK is registered.
	second := newSignedCmdTx(t, e, testIP, alice, CmdEnable)
	second.urs = first.urs
	_, err := second.process(t, e, testIP)
	wantSentinel(t, err, ErrInvalidURS)
	wantRejectTIF(t, err, TIFIPMatched|TIFClientFailure)

	account, _ := e.AccountByIDK(alice.pub)
	if account.Status != StatusActive {
		t.Fatal("failed URS replay must not change state")
	}
}

func TestQueryReportsDisabledStateWithoutFailure(t *testing.T) {
	e := NewEngine()
	alice := mustKey(t)
	if _, err := e.ProvisionAccount(alice.pub, nil); err != nil {
		t.Fatal(err)
	}
	disable := newSignedCmdTx(t, e, testIP, alice, CmdDisable)
	disableOut, disableErr := disable.process(t, e, testIP)
	mustOutcome(t, disableOut, disableErr)

	query := newSignedCmdTx(t, e, testIP, alice, CmdQuery)
	out, err := query.process(t, e, testIP)
	mustOutcome(t, out, err)
	assertTIF(t, out.TIF, TIFIDMatch|TIFIPMatched|TIFSQRLDisabled)
	if out.Authenticated || out.Session != nil {
		t.Fatal("query must not create a session")
	}
}

func TestMalformedSubmissions(t *testing.T) {
	e := NewEngine()
	key := mustKey(t)
	clientOnly := sqrl64([]byte("ver=1\r\ncmd=ident\r\nidk=" + keyTokenOf(key.pub)))

	out, err := e.Process(Request{})
	if out == nil || !out.TIF.Has(TIFClientFailure) {
		t.Fatalf("empty request outcome TIF = %+v", out)
	}
	wantSentinel(t, err, ErrMalformedPayload)

	out, err = e.Process(Request{Client: clientOnly, Server: "@@not-base64@@", ClientIP: testIP})
	if out == nil || !out.TIF.Has(TIFClientFailure) {
		t.Fatalf("bad server outcome TIF = %+v", out)
	}
	wantSentinel(t, err, ErrMalformedServer)

	x := mintTx(t, e, testIP)
	x.setClient(t, commandFields(key, CmdIdent)...)
	// IDS left empty.
	_, err = x.process(t, e, testIP)
	wantSentinel(t, err, ErrInvalidSignature)
}

func TestEngineSecretIsolationRejectsForeignNuts(t *testing.T) {
	e1 := NewEngine(WithSecret([]byte("engine-one-secret-key-0123456789")))
	e2 := NewEngine(WithSecret([]byte("engine-two-secret-key-0123456789")))
	alice := mustKey(t)
	if _, err := e1.ProvisionAccount(alice.pub, nil); err != nil {
		t.Fatal(err)
	}
	x := newSignedCmdTx(t, e1, testIP, alice, CmdIdent)
	_, err := e2.Process(x.request(testIP))
	wantSentinel(t, err, ErrInvalidNut)
	wantRejectTIF(t, err, TIFClientFailure)
}

func TestPruneExpiredNuts(t *testing.T) {
	clock := newFakeClock()
	e := NewEngine(WithClock(clock.now), WithNutTTL(time.Minute))
	if _, err := e.MintChallenge(""); err != nil {
		t.Fatal(err)
	}
	if _, err := e.MintChallenge(""); err != nil {
		t.Fatal(err)
	}
	if e.NutCount() != 2 {
		t.Fatalf("NutCount = %d, want 2", e.NutCount())
	}
	clock.advance(2 * time.Minute)
	if removed := e.PruneNuts(); removed != 2 {
		t.Fatalf("pruned = %d, want 2", removed)
	}
	if e.NutCount() != 0 {
		t.Fatalf("NutCount after prune = %d, want 0", e.NutCount())
	}
}

func TestHTTPGatewayRoundTripTIFAndReplay(t *testing.T) {
	e := NewEngine()
	gateway := NewHTTPGateway(e)
	mux := http.NewServeMux()
	mux.Handle("/sqrl", gateway)
	mux.HandleFunc("/mint", e.MintHandler())

	mintRecorder := serveForm(t, e.MintHandler(), "/mint", nil, testIP+":51000")
	if mintRecorder.Code != http.StatusOK {
		t.Fatalf("mint status = %d body=%s", mintRecorder.Code, mintRecorder.Body.String())
	}
	mintForm := parseFormBody(t, mintRecorder.Body.String())
	serverTicket := mintForm.Get("server")
	if serverTicket == "" || mintForm.Get("nut") == "" {
		t.Fatalf("mint response missing nut/server: %v", mintForm)
	}

	alice := mustKey(t)
	x := &tx{server: serverTicket}
	x.setClient(t, commandFields(alice, CmdIdent, [2]string{"opt", "sqrlonly"})...)
	x.signIDS(alice)
	form := url.Values{}
	form.Set("client", x.client)
	form.Set("server", x.server)
	form.Set("ids", x.ids)

	recorder := serveForm(t, mux, "/sqrl", form, testIP+":51001")
	if recorder.Code != http.StatusOK {
		t.Fatalf("sqrl status = %d body=%s", recorder.Code, recorder.Body.String())
	}
	response := parseFormBody(t, recorder.Body.String())
	if response.Get("tif") != "0005" {
		t.Fatalf("response tif = %q body=%s", response.Get("tif"), recorder.Body.String())
	}
	if response.Get("server") == "" {
		t.Fatal("response must carry next server ticket")
	}

	// Replaying the exact HTTP form must be rejected at the nut layer and
	// reported through the TIF wire field.
	replayRecorder := serveForm(t, mux, "/sqrl", form, testIP+":51002")
	if replayRecorder.Code != http.StatusOK {
		t.Fatalf("replay status = %d", replayRecorder.Code)
	}
	replayForm := parseFormBody(t, replayRecorder.Body.String())
	if replayForm.Get("tif") != "0040" {
		t.Fatalf("replay tif = %q, want 0040", replayForm.Get("tif"))
	}

	// GET is not allowed on the SQRL endpoint.
	getReq := httptestNewRequestGet("/sqrl")
	getRecorder := newRecorder()
	gateway.ServeHTTP(getRecorder, getReq)
	if getRecorder.Code != http.StatusMethodNotAllowed {
		t.Fatalf("GET status = %d, want 405", getRecorder.Code)
	}
}

func TestHTTPGatewayTrustForwardedFor(t *testing.T) {
	e := NewEngine()
	gateway := NewHTTPGateway(e)
	gateway.TrustXForwardedFor = true

	mintReq := httptestNewRequestGet("/mint")
	mintReq.RemoteAddr = "10.0.0.1:9999"
	mintReq.Header.Set("X-Forwarded-For", "198.51.100.23, 10.0.0.1")
	mintW := newRecorder()
	gateway.MintHandler().ServeHTTP(mintW, mintReq)
	mintForm := parseFormBody(t, mintW.Body.String())

	alice := mustKey(t)
	x := &tx{server: mintForm.Get("server")}
	x.setClient(t, commandFields(alice, CmdIdent)...)
	x.signIDS(alice)
	form := url.Values{}
	form.Set("client", x.client)
	form.Set("server", x.server)
	form.Set("ids", x.ids)

	req := httptestNewRequestPostForm("/sqrl", form)
	req.RemoteAddr = "10.0.0.1:9999"
	req.Header.Set("X-Forwarded-For", "198.51.100.23, 10.0.0.1")
	w := newRecorder()
	gateway.ServeHTTP(w, req)
	if w.Code != http.StatusOK {
		t.Fatalf("status=%d body=%s", w.Code, w.Body.String())
	}
	resp := parseFormBody(t, w.Body.String())
	if resp.Get("tif") != "0005" {
		t.Fatalf("XFF-bound login tif = %q, want 0005 (body=%s)", resp.Get("tif"), w.Body.String())
	}
}
