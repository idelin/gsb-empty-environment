package stepup_test

import (
	"errors"
	"sync"
	"testing"
	"time"

	"formal.local/w05-f5a836c0bc/stepup"
)

func TestChallengeStoreTicketVerificationFlow(t *testing.T) {
	policy := paymentPolicy(t)
	clock := newFakeClock(fixedBase)
	store := stepup.NewChallengeStoreWithClock(10*time.Minute, clock.current)
	verifier := stepup.NewStepUpVerifier(policy, store)
	verifier.Now = func() time.Time { return clock.current().Add(2 * time.Second) }

	original := stepup.Claims{
		Subject:  sessionUser,
		ACR:      acrLoa1,
		AMR:      []string{"pwd"},
		AuthTime: fixedBase.Unix() - 600,
	}
	challenge := stepUpChallenge(policy, original.Subject, clock.current())
	ticketID, err := store.Save(challenge, original.Subject)
	if err != nil {
		t.Fatalf("store.Save: %v", err)
	}
	if ticketID == "" {
		t.Fatal("expected non-empty ticket id")
	}

	stored, err := store.Get(ticketID)
	if err != nil {
		t.Fatalf("store.Get: %v", err)
	}
	if stored.Subject != sessionUser || !stored.IssuedAt.Equal(fixedBase) {
		t.Fatalf("stored challenge binding wrong: subject=%q issued=%v", stored.Subject, stored.IssuedAt)
	}

	fresh := stepup.Claims{
		Subject:  sessionUser,
		ACR:      acrLoa3,
		AMR:      []string{"pwd", "mfa"},
		AuthTime: fixedBase.Unix() + 1,
	}
	if err := verifier.VerifyTicket(ticketID, fresh); err != nil {
		t.Fatalf("VerifyTicket with upgraded credential: %v", err)
	}

	// Tickets are single-use: replaying the same ticket must be rejected.
	if err := verifier.VerifyTicket(ticketID, fresh); !errors.Is(err, stepup.ErrTicketConsumed) {
		t.Fatalf("ticket reuse error = %v, want ErrTicketConsumed", err)
	}

	// A fresh ticket bound to the same challenge baseline rejects the old
	// credential through the stateful verifier.
	secondChallenge := stepUpChallenge(policy, sessionUser, clock.current())
	secondID, err := store.Save(secondChallenge, sessionUser)
	if err != nil {
		t.Fatalf("store.Save second: %v", err)
	}
	old := original
	if err := verifier.VerifyTicket(secondID, old); !errors.Is(err, stepup.ErrReplayed) {
		t.Fatalf("stateful replay error = %v, want ErrReplayed", err)
	}
}

func TestChallengeStoreExpiryAndUnknownTicket(t *testing.T) {
	clock := newFakeClock(fixedBase)
	store := stepup.NewChallengeStoreWithClock(time.Second, clock.current)
	challenge := stepUpChallenge(paymentPolicy(t), sessionUser, clock.current())
	ticketID, err := store.Save(challenge, sessionUser)
	if err != nil {
		t.Fatalf("Save: %v", err)
	}

	clock.advance(2 * time.Second)
	if _, err := store.Get(ticketID); !errors.Is(err, stepup.ErrChallengeExpired) {
		t.Fatalf("expired Get error = %v, want ErrChallengeExpired", err)
	}

	if _, err := store.Get("does-not-exist"); !errors.Is(err, stepup.ErrTicketNotFound) {
		t.Fatalf("unknown Get error = %v, want ErrTicketNotFound", err)
	}
	if err := store.Consume("does-not-exist"); !errors.Is(err, stepup.ErrTicketNotFound) {
		t.Fatalf("unknown Consume error = %v, want ErrTicketNotFound", err)
	}
}

func TestChallengeStoreConcurrentAccess(t *testing.T) {
	store := stepup.NewChallengeStore(0) // default TTL
	policy := paymentPolicy(t)
	challenge := stepUpChallenge(policy, sessionUser, fixedBase)

	var wg sync.WaitGroup
	for i := 0; i < 32; i++ {
		wg.Add(1)
		go func(i int) {
			defer wg.Done()
			id, err := store.Save(challenge, sessionUser)
			if err != nil {
				t.Errorf("Save: %v", err)
				return
			}
			if _, err := store.Get(id); err != nil {
				t.Errorf("Get: %v", err)
			}
			if err := store.Consume(id); err != nil {
				t.Errorf("Consume: %v", err)
			}
		}(i)
	}
	wg.Wait()
}

func TestStepUpVerifierRejectsUnknownTicket(t *testing.T) {
	verifier := stepup.NewStepUpVerifier(paymentPolicy(t), stepup.NewChallengeStore(time.Minute))
	err := verifier.VerifyTicket("missing", stepup.Claims{Subject: sessionUser})
	if !errors.Is(err, stepup.ErrTicketNotFound) {
		t.Fatalf("VerifyTicket missing = %v, want ErrTicketNotFound", err)
	}
}
