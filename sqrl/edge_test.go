package sqrl

import (
	"net/http"
	"strings"
	"testing"
)

func TestQueryUnknownIdentityIsInformational(t *testing.T) {
	e := NewEngine()
	stranger := mustKey(t)
	x := newSignedCmdTx(t, e, testIP, stranger, CmdQuery)
	out, err := x.process(t, e, testIP)
	mustOutcome(t, out, err)
	assertTIF(t, out.TIF, TIFIPMatched) // no ID match bit
	if out.Authenticated || out.Account != nil {
		t.Fatal("unknown query must not authenticate or resolve an account")
	}
}

func TestQueryRetiredKeyRejected(t *testing.T) {
	e := NewEngine()
	oldID := mustKey(t)
	newID := mustKey(t)
	if _, err := e.ProvisionAccount(oldID.pub, nil); err != nil {
		t.Fatal(err)
	}
	rot := mintTx(t, e, testIP)
	rot.setClient(t,
		[2]string{"ver", "1"}, [2]string{"cmd", "ident"},
		[2]string{"idk", keyTokenOf(newID.pub)},
		[2]string{"pidk", keyTokenOf(oldID.pub)},
	)
	rot.signIDS(newID)
	rot.signPIDS(oldID)
	rotOut, rotErr := rot.process(t, e, testIP)
	mustOutcome(t, rotOut, rotErr)

	q := newSignedCmdTx(t, e, testIP, oldID, CmdQuery)
	_, err := q.process(t, e, testIP)
	wantSentinel(t, err, ErrIdentityRetired)
}

func TestDisableUnknownIdentity(t *testing.T) {
	e := NewEngine()
	stranger := mustKey(t)
	x := newSignedCmdTx(t, e, testIP, stranger, CmdDisable)
	_, err := x.process(t, e, testIP)
	wantSentinel(t, err, ErrUnknownIdentity)
	wantRejectTIF(t, err, TIFIPMatched|TIFCommandFailed)
}

func TestEnableCannotResurrectRemovedAccount(t *testing.T) {
	e := NewEngine()
	bob := mustKey(t)
	unlock := mustKey(t)
	if _, err := e.ProvisionAccount(bob.pub, unlock.pub); err != nil {
		t.Fatal(err)
	}
	remove := newSignedCmdTx(t, e, testIP, bob, CmdRemove)
	remove.signURS(unlock)
	removeOut, removeErr := remove.process(t, e, testIP)
	mustOutcome(t, removeOut, removeErr)

	enable := newSignedCmdTx(t, e, testIP, bob, CmdEnable)
	enable.signURS(unlock)
	_, err := enable.process(t, e, testIP)
	wantSentinel(t, err, ErrAccountRemoved)
	wantRejectTIF(t, err, TIFIDMatch|TIFIPMatched|TIFCommandFailed)

	account, _ := e.AccountByIDK(bob.pub)
	if account.Status != StatusRemoved {
		t.Fatalf("removed account must stay tombstoned, got %s", account.Status)
	}
}

func TestHTTPMalformedFormReturns400(t *testing.T) {
	e := NewEngine()
	gateway := NewHTTPGateway(e)
	req := newRecorderRequestPost("/sqrl", strings.NewReader("client=%zz&server=abc"))
	req.Header.Set("Content-Type", "application/x-www-form-urlencoded")
	recorder := newRecorder()
	gateway.ServeHTTP(recorder, req)
	if recorder.Code != http.StatusBadRequest {
		t.Fatalf("malformed form status = %d, want 400 (body=%s)", recorder.Code, recorder.Body.String())
	}
}

func TestProvisionValidationAndPreviousLookup(t *testing.T) {
	e := NewEngine()
	good := mustKey(t)
	if _, err := e.ProvisionAccount([]byte("short"), good.pub); err != ErrInvalidKey {
		t.Fatalf("short idk err = %v, want ErrInvalidKey", err)
	}
	if _, err := e.ProvisionAccount(good.pub, []byte("short")); err != ErrInvalidKey {
		t.Fatalf("short vuk err = %v, want ErrInvalidKey", err)
	}
	account, err := e.ProvisionAccount(good.pub, nil)
	if err != nil {
		t.Fatalf("provision: %v", err)
	}
	if _, err := e.ProvisionAccount(good.pub, nil); err != ErrAccountExists {
		t.Fatalf("duplicate provision err = %v, want ErrAccountExists", err)
	}

	rotated := mustKey(t)
	rot := mintTx(t, e, testIP)
	rot.setClient(t,
		[2]string{"ver", "1"}, [2]string{"cmd", "ident"},
		[2]string{"idk", keyTokenOf(rotated.pub)},
		[2]string{"pidk", keyTokenOf(good.pub)},
	)
	rot.signIDS(rotated)
	rot.signPIDS(good)
	rotOut, rotErr := rot.process(t, e, testIP)
	mustOutcome(t, rotOut, rotErr)

	previous, ok := e.AccountByPreviousIDK(good.pub)
	if !ok || previous.ID != account.ID {
		t.Fatalf("AccountByPreviousIDK did not resolve rotated account: %+v ok=%v", previous, ok)
	}
	// Re-provisioning a rotated-away historical key is rejected.
	if _, err := e.ProvisionAccount(good.pub, nil); err != ErrAccountExists {
		t.Fatalf("historical key reprovision err = %v, want ErrAccountExists", err)
	}
}

func TestRotationCannotAdoptForeignHistoricalKey(t *testing.T) {
	e := NewEngine()
	alice := mustKey(t)
	if _, err := e.ProvisionAccount(alice.pub, nil); err != nil {
		t.Fatal(err)
	}
	malloryOld := mustKey(t)
	malloryNew := mustKey(t)
	if _, err := e.ProvisionAccount(malloryOld.pub, nil); err != nil {
		t.Fatal(err)
	}

	// Mallory rotates to malloryNew; malloryOld becomes historical.
	mRotate := mintTx(t, e, testIP)
	mRotate.setClient(t,
		[2]string{"ver", "1"}, [2]string{"cmd", "ident"},
		[2]string{"idk", keyTokenOf(malloryNew.pub)},
		[2]string{"pidk", keyTokenOf(malloryOld.pub)},
	)
	mRotate.signIDS(malloryNew)
	mRotate.signPIDS(malloryOld)
	mRotateOut, mRotateErr := mRotate.process(t, e, testIP)
	mustOutcome(t, mRotateOut, mRotateErr)

	// Alice's rotation tries to adopt Mallory's retired key as her new idk.
	attack := mintTx(t, e, testIP)
	attack.setClient(t,
		[2]string{"ver", "1"}, [2]string{"cmd", "ident"},
		[2]string{"idk", keyTokenOf(malloryOld.pub)},
		[2]string{"pidk", keyTokenOf(alice.pub)},
	)
	attack.signIDS(malloryOld)
	attack.signPIDS(alice)
	_, err := attack.process(t, e, testIP)
	wantSentinel(t, err, ErrIDKConflict)

	aliceAcct, _ := e.AccountByIDK(alice.pub)
	if !keysEqual(aliceAcct.IDK, alice.pub) || len(aliceAcct.History) != 0 {
		t.Fatalf("alice account altered: %+v", aliceAcct)
	}
	malloryAcct, _ := e.AccountByIDK(malloryNew.pub)
	if !keysEqual(malloryAcct.IDK, malloryNew.pub) || len(malloryAcct.History) != 1 {
		t.Fatalf("mallory account altered: %+v", malloryAcct)
	}
}
