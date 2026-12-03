package happyeyeballs_test

import (
	"testing"
	"time"

	he "prescreen.local/ps-62a2678b6a"
)

func TestDefaultConstants(t *testing.T) {
	if he.DefaultResolutionDelay != 50*time.Millisecond {
		t.Errorf("DefaultResolutionDelay = %v, want 50ms", he.DefaultResolutionDelay)
	}
	if he.DefaultConnectionAttemptDelay != 250*time.Millisecond {
		t.Errorf("DefaultConnectionAttemptDelay = %v, want 250ms", he.DefaultConnectionAttemptDelay)
	}
}

func TestNew_DefaultConfig(t *testing.T) {
	cfg := he.New().Config()
	if cfg.ResolutionDelay != 50*time.Millisecond {
		t.Errorf("ResolutionDelay = %v", cfg.ResolutionDelay)
	}
	if cfg.AttemptDelay != 250*time.Millisecond {
		t.Errorf("AttemptDelay = %v", cfg.AttemptDelay)
	}
	if cfg.MaxSameFamily != 1 {
		t.Errorf("MaxSameFamily = %d, want 1", cfg.MaxSameFamily)
	}
	if cfg.Resolver == nil || cfg.Dialer == nil || cfg.FastFail == nil {
		t.Fatalf("default abstractions/classifier not wired: %+v", cfg)
	}
}

func TestOption_AttemptDelayClampedToBounds(t *testing.T) {
	t.Run("clamped to upper bound", func(t *testing.T) {
		cfg := he.New(
			he.WithConnectionAttemptDelay(time.Hour),
			he.WithAttemptDelayBounds(10*time.Millisecond, time.Second),
		).Config()
		if cfg.AttemptDelay != time.Second {
			t.Fatalf("AttemptDelay = %v, want clamped 1s", cfg.AttemptDelay)
		}
	})

	t.Run("clamped to lower bound", func(t *testing.T) {
		cfg := he.New(
			he.WithConnectionAttemptDelay(time.Millisecond),
			he.WithAttemptDelayBounds(10*time.Millisecond, time.Second),
		).Config()
		if cfg.AttemptDelay != 10*time.Millisecond {
			t.Fatalf("AttemptDelay = %v, want clamped 10ms", cfg.AttemptDelay)
		}
	})

	t.Run("within bounds preserved", func(t *testing.T) {
		cfg := he.New(
			he.WithConnectionAttemptDelay(42*time.Millisecond),
			he.WithAttemptDelayBounds(10*time.Millisecond, time.Second),
		).Config()
		if cfg.AttemptDelay != 42*time.Millisecond {
			t.Fatalf("AttemptDelay = %v, want 42ms", cfg.AttemptDelay)
		}
	})

	t.Run("swapped bounds normalized", func(t *testing.T) {
		cfg := he.New(
			he.WithConnectionAttemptDelay(100*time.Millisecond),
			he.WithAttemptDelayBounds(time.Second, 10*time.Millisecond),
		).Config()
		if cfg.MinAttemptDelay != 10*time.Millisecond || cfg.MaxAttemptDelay != time.Second {
			t.Fatalf("bounds not normalized: min=%v max=%v", cfg.MinAttemptDelay, cfg.MaxAttemptDelay)
		}
		if cfg.AttemptDelay != 100*time.Millisecond {
			t.Fatalf("AttemptDelay = %v, want 100ms", cfg.AttemptDelay)
		}
	})
}

func TestOption_InjectedAbstractions(t *testing.T) {
	resolver := newScriptedResolver()
	dialer := newFakeDialer()
	cfg := he.New(he.WithResolver(resolver), he.WithDialer(dialer)).Config()
	if cfg.Resolver != he.DNSResolver(resolver) {
		t.Fatal("resolver injection not preserved")
	}
	if cfg.Dialer != he.Dialer(dialer) {
		t.Fatal("dialer injection not preserved")
	}
}
