package recover

import "testing"

func TestDefaultConfigMatchesContract(t *testing.T) {
	cfg := DefaultConfig()
	if cfg.PageSize != PageSize || PageSize != 32<<10 {
		t.Fatalf("PageSize = %d, want 32768", cfg.PageSize)
	}
	if cfg.MaxRecordBytes != DefaultMaxRecordBytes || DefaultMaxRecordBytes != 128<<10 {
		t.Fatalf("MaxRecordBytes = %d, want 131072", cfg.MaxRecordBytes)
	}
	if cfg.MaxFragmentPayload != PageSize-HeaderSize {
		t.Fatalf("MaxFragmentPayload = %d, want %d", cfg.MaxFragmentPayload, PageSize-HeaderSize)
	}
}

func TestNormalizeClampsResourceBounds(t *testing.T) {
	cfg := normalizeConfig(Config{
		PageSize:           1_000_000,
		MaxRecordBytes:     1_000_000,
		MaxFragmentPayload: 1_000_000,
	})
	if cfg.MaxRecordBytes != DefaultMaxRecordBytes {
		t.Fatalf("MaxRecordBytes clamped to %d", cfg.MaxRecordBytes)
	}
	if cfg.MaxFragmentPayload != cfg.PageSize-HeaderSize {
		t.Fatalf("MaxFragmentPayload = %d, want page-contained limit %d",
			cfg.MaxFragmentPayload, cfg.PageSize-HeaderSize)
	}

	small := normalizeConfig(Config{PageSize: 128, MaxRecordBytes: 64, MaxFragmentPayload: 40})
	if small.PageSize != 128 || small.MaxRecordBytes != 64 || small.MaxFragmentPayload != 40 {
		t.Fatalf("small config not preserved: %+v", small)
	}
}

func TestNewWithConfigRejectsOutOfRange(t *testing.T) {
	if _, err := NewWithConfig(Config{PageSize: 4, MaxRecordBytes: 16, MaxFragmentPayload: 0, ChecksumMask: 1}); err == nil {
		t.Fatal("expected error for PageSize < HeaderSize")
	}
	if _, err := NewWithConfig(Config{PageSize: PageSize, MaxRecordBytes: DefaultMaxRecordBytes + 1, MaxFragmentPayload: 0}); err == nil {
		t.Fatal("expected error for MaxRecordBytes above 128 KiB")
	}
	if _, err := NewWithConfig(Config{PageSize: PageSize, MaxRecordBytes: 1024, MaxFragmentPayload: PageSize}); err == nil {
		t.Fatal("expected error for fragment length beyond page containment")
	}
	if machine, err := NewWithConfig(DefaultConfig()); err != nil || machine == nil {
		t.Fatalf("DefaultConfig rejected: %v", err)
	}
}

func TestAssemblyBufferCapacityBounded(t *testing.T) {
	machine := New()
	if machine.recBuf != nil {
		t.Fatal("assembly buffer must be allocated lazily")
	}
	machine.openRecord(0)
	if cap(machine.recBuf) != DefaultMaxRecordBytes {
		t.Fatalf("default assembly capacity = %d, want %d", cap(machine.recBuf), DefaultMaxRecordBytes)
	}
	machine.clearAssembly()
	if machine.recBuf != nil {
		t.Fatal("clearAssembly must release the buffer")
	}

	capped := New(WithMaxRecordBytes(64))
	capped.openRecord(10)
	if cap(capped.recBuf) != 64 {
		t.Fatalf("capped assembly capacity = %d, want 64", cap(capped.recBuf))
	}
}

func TestZeroHeaderConstantIsAllZero(t *testing.T) {
	for _, b := range zeroHeader[:] {
		if b != 0 {
			t.Fatal("zeroHeader must be all zeros")
		}
	}
}
