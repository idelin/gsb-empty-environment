package txnstore

import (
	"context"
	"errors"
	"testing"
	"time"
)

func TestIntentPushAndResolution(t *testing.T) {
	ctx := context.Background()

	t.Run("higher priority pushes write timestamp", func(t *testing.T) {
		e, mc := newTestEngine(t, false)

		writer := mustBegin(t, e, "writer", "n1", 1)
		mc.advance(10 * 1e6)
		reader := mustBegin(t, e, "reader", "n2", 10)

		if err := writer.Put(ctx, "k1", []byte("w")); err != nil {
			t.Fatalf("put: %v", err)
		}
		originalWriteTS := writer.WriteTS()

		done := make(chan struct{})
		var readErr error
		var readVal []byte
		go func() {
			readVal, readErr = reader.Get(ctx, "k1")
			close(done)
		}()

		waitUntil(t, testWaitTimeout, func() bool {
			return len(e.outgoingEdges("reader")) == 1
		})

		rec, _ := e.Record("writer")
		if rec.WriteTS.Compare(reader.ReadTS()) < 0 {
			t.Fatalf("owner writeTS not pushed to reader readTS: owner=%s reader=%s",
				rec.WriteTS, reader.ReadTS())
		}
		if !rec.WriteTS.After(originalWriteTS) {
			t.Fatalf("writeTS did not move: %s", rec.WriteTS)
		}

		if err := writer.Commit(); err != nil {
			t.Fatalf("commit: %v", err)
		}
		<-done
		if readErr != nil || string(readVal) != "w" {
			t.Fatalf("reader after commit: value=%q err=%v", readVal, readErr)
		}

		committed, _ := e.Record("writer")
		if committed.Status != COMMITTED || !committed.WriteTS.After(originalWriteTS) {
			t.Fatalf("commit did not preserve pushed timestamp: %+v", committed)
		}
	})

	t.Run("staging owner cannot be pushed and is aborted", func(t *testing.T) {
		e, mc := newTestEngine(t, false)

		writer := mustBegin(t, e, "writer", "n1", 1)
		if err := writer.Put(ctx, "k1", []byte("w")); err != nil {
			t.Fatalf("put: %v", err)
		}
		if err := writer.EnterStaging(); err != nil {
			t.Fatalf("staging: %v", err)
		}

		mc.advance(10 * 1e6)
		reader := mustBegin(t, e, "reader", "n2", 10)

		v, err := reader.Get(ctx, "k1")
		if err != nil || v != nil {
			t.Fatalf("read after force abort: value=%q err=%v", v, err)
		}

		rec, _ := e.Record("writer")
		if rec.Status != ABORTED {
			t.Fatalf("staging owner not aborted: %s", rec.Status)
		}
		var pushErr *PushAbortError
		if !errors.As(writer.AbortErr(), &pushErr) {
			t.Fatalf("want PushAbortError, got %v", writer.AbortErr())
		}
		if e.IntentCount() != 0 {
			t.Fatalf("aborted intent not cleaned up: %d intents", e.IntentCount())
		}
	})

	t.Run("owner that read the key is force aborted", func(t *testing.T) {
		e, mc := newTestEngine(t, false)

		writer := mustBegin(t, e, "writer", "n1", 1)
		if _, err := writer.Get(ctx, "k1"); err != nil {
			t.Fatalf("owner read: %v", err)
		}
		if err := writer.Put(ctx, "k1", []byte("w")); err != nil {
			t.Fatalf("put: %v", err)
		}

		mc.advance(10 * 1e6)
		reader := mustBegin(t, e, "reader", "n2", 10)
		if _, err := reader.Get(ctx, "k1"); err != nil {
			t.Fatalf("reader get: %v", err)
		}

		rec, _ := e.Record("writer")
		if rec.Status != ABORTED {
			t.Fatalf("reader-writer owner not aborted: %s", rec.Status)
		}
		var pushErr *PushAbortError
		if !errors.As(writer.AbortErr(), &pushErr) {
			t.Fatalf("want PushAbortError, got %v", writer.AbortErr())
		}
	})

	t.Run("lower priority reader waits until abort", func(t *testing.T) {
		e, mc := newTestEngine(t, false)

		writer := mustBegin(t, e, "writer", "n1", 10)
		if err := writer.Put(ctx, "k1", []byte("w")); err != nil {
			t.Fatalf("put: %v", err)
		}

		mc.advance(10 * 1e6)
		reader := mustBegin(t, e, "reader", "n2", 1)

		done := make(chan error, 1)
		go func() {
			_, err := reader.Get(ctx, "k1")
			done <- err
		}()

		waitUntil(t, testWaitTimeout, func() bool {
			return len(e.outgoingEdges("reader")) == 1
		})
		rec, _ := e.Record("writer")
		if rec.Status != PENDING {
			t.Fatalf("high-priority owner must keep running, got %s", rec.Status)
		}

		if err := writer.Abort(); err != nil {
			t.Fatalf("abort: %v", err)
		}
		if err := <-done; err != nil {
			t.Fatalf("reader should resume after abort: %v", err)
		}
	})
}

func TestCommittedIntentAsyncResolution(t *testing.T) {
	ctx := context.Background()
	e, mc := newTestEngine(t, true)

	writer := mustBegin(t, e, "writer", "n1", 1)
	if err := writer.Put(ctx, "k1", []byte("v1")); err != nil {
		t.Fatalf("put: %v", err)
	}
	if err := writer.Commit(); err != nil {
		t.Fatalf("commit: %v", err)
	}

	// The intent lingers until the asynchronous sweep or on-demand
	// resolution runs.
	waitUntil(t, testWaitTimeout, func() bool { return e.IntentCount() == 0 })

	mc.advance(10 * 1e6)
	reader := mustBegin(t, e, "reader", "n2", 1)
	v, err := reader.Get(ctx, "k1")
	if err != nil || string(v) != "v1" {
		t.Fatalf("committed intent read: value=%q err=%v", v, err)
	}
}

const testWaitTimeout = 5 * time.Second
