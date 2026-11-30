package txnstore

import (
	"context"
	"errors"
	"testing"
)

func TestUncertaintyReadRefresh(t *testing.T) {
	ctx := context.Background()

	t.Run("refresh succeeds without restart", func(t *testing.T) {
		e, mc := newTestEngine(t, false)

		reader := mustBegin(t, e, "reader", "n1", 1)
		readerTS := reader.ReadTS()

		if v, err := reader.Get(ctx, "other"); err != nil || v != nil {
			t.Fatalf("initial read: value=%q err=%v", v, err)
		}

		mc.advance(50 * 1e6)
		writer := mustBegin(t, e, "writer", "n2", 1)
		if err := writer.Put(ctx, "k1", []byte("v1")); err != nil {
			t.Fatalf("put: %v", err)
		}
		if err := writer.Commit(); err != nil {
			t.Fatalf("commit: %v", err)
		}
		versionTS := writer.WriteTS()

		v, err := reader.Get(ctx, "k1")
		if err != nil {
			t.Fatalf("uncertain read should refresh, got err=%v", err)
		}
		if string(v) != "v1" {
			t.Fatalf("want v1, got %q", v)
		}
		if !reader.ReadTS().Equal(versionTS) {
			t.Fatalf("readTS not pushed to %s, got %s", versionTS, reader.ReadTS())
		}
		if readerTS.Equal(reader.ReadTS()) {
			t.Fatal("read timestamp was not advanced")
		}
	})

	t.Run("refresh fails with retry error", func(t *testing.T) {
		e, mc := newTestEngine(t, false)

		reader := mustBegin(t, e, "reader", "n1", 1)
		if _, err := reader.Get(ctx, "other"); err != nil {
			t.Fatalf("seed read: %v", err)
		}

		// A previously read key receives a foreign write inside the future
		// refresh window (readTS, verTS].
		mc.advance(40 * 1e6)
		otherWriter := mustBegin(t, e, "other-writer", "n2", 1)
		if err := otherWriter.Put(ctx, "other", []byte("late")); err != nil {
			t.Fatalf("put other: %v", err)
		}
		if err := otherWriter.Commit(); err != nil {
			t.Fatalf("commit other: %v", err)
		}

		mc.advance(10 * 1e6)
		k1Writer := mustBegin(t, e, "k1-writer", "n2", 1)
		if err := k1Writer.Put(ctx, "k1", []byte("v1")); err != nil {
			t.Fatalf("put k1: %v", err)
		}
		if err := k1Writer.Commit(); err != nil {
			t.Fatalf("commit k1: %v", err)
		}

		_, err := reader.Get(ctx, "k1")
		if !errors.Is(err, ErrReadWithinUncertaintyRetry) {
			t.Fatalf("want ErrReadWithinUncertaintyRetry, got %v", err)
		}
	})

	t.Run("same node versions are not uncertain", func(t *testing.T) {
		e, mc := newTestEngine(t, false)

		reader := mustBegin(t, e, "reader", "n1", 1)
		before := reader.ReadTS()

		mc.advance(50 * 1e6)
		writer := mustBegin(t, e, "local-writer", "n1", 1)
		if err := writer.Put(ctx, "k1", []byte("v1")); err != nil {
			t.Fatalf("put: %v", err)
		}
		if err := writer.Commit(); err != nil {
			t.Fatalf("commit: %v", err)
		}

		// Version is above the snapshot so it is simply not visible, but
		// because it originates on the same node no refresh happens.
		v, err := reader.Get(ctx, "k1")
		if err != nil || v != nil {
			t.Fatalf("same-node future version: value=%q err=%v", v, err)
		}
		if !reader.ReadTS().Equal(before) {
			t.Fatalf("readTS changed for same-node version: %s", reader.ReadTS())
		}
	})

	t.Run("versions beyond maxTS are outside uncertainty", func(t *testing.T) {
		e, mc := newTestEngine(t, false)

		reader := mustBegin(t, e, "reader", "n1", 1)
		before := reader.ReadTS()

		mc.advance(150 * 1e6)
		writer := mustBegin(t, e, "far-writer", "n2", 1)
		if err := writer.Put(ctx, "k1", []byte("future")); err != nil {
			t.Fatalf("put: %v", err)
		}
		if err := writer.Commit(); err != nil {
			t.Fatalf("commit: %v", err)
		}

		v, err := reader.Get(ctx, "k1")
		if err != nil || v != nil {
			t.Fatalf("beyond-maxTS read: value=%q err=%v", v, err)
		}
		if !reader.ReadTS().Equal(before) {
			t.Fatalf("readTS changed beyond maxTS: %s", reader.ReadTS())
		}
	})
}
