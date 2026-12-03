package csmssecurity

import (
	"crypto/ed25519"
	"crypto/rand"
	"errors"
	"testing"
	"time"
)

func buildTestChain(t *testing.T, deviceID, chainID string, count int) (ed25519.PublicKey, ed25519.PrivateKey, []OfflineRecord) {
	t.Helper()
	publicKey, privateKey, err := ed25519.GenerateKey(rand.Reader)
	if err != nil {
		t.Fatal(err)
	}
	builder, err := NewOfflineChainBuilder(deviceID, chainID, privateKey)
	if err != nil {
		t.Fatal(err)
	}
	start := time.Date(2026, 12, 4, 8, 0, 0, 0, time.UTC)
	records := make([]OfflineRecord, 0, count)
	for i := 0; i < count; i++ {
		record, err := builder.Append(OfflineTransaction{
			TransactionID: "TX-" + string(rune('A'+i)),
			StartedAt:     start.Add(time.Duration(i) * time.Hour),
			EndedAt:       start.Add(time.Duration(i+1) * time.Hour),
			MeterStartWh:  uint64(i * 1000),
			MeterStopWh:   uint64((i + 1) * 1000),
			AmountMinor:   int64(100 + i),
			Currency:      "CNY",
		})
		if err != nil {
			t.Fatal(err)
		}
		records = append(records, record)
	}
	return publicKey, privateKey, records
}

func TestOfflineChainBuilderAndAuditVerification(t *testing.T) {
	publicKey, _, records := buildTestChain(t, "CP-001", "offline-20261204", 3)
	if len(records) != 3 {
		t.Fatal("unexpected record count")
	}
	for i, record := range records {
		if record.Sequence != uint64(i+1) {
			t.Fatalf("record %d sequence = %d", i, record.Sequence)
		}
		if err := record.Verify(publicKey); err != nil {
			t.Fatalf("record %d signature: %v", i, err)
		}
	}
	head, err := VerifyOfflineChain(records, publicKey)
	if err != nil {
		t.Fatal(err)
	}
	if head.Sequence != 3 || head.ChainID != "offline-20261204" || head.DeviceID != "CP-001" {
		t.Fatalf("unexpected head: %+v", head)
	}
}

func TestOfflineChainDetectsTamperingAndLinkBreaks(t *testing.T) {
	publicKey, privateKey, records := buildTestChain(t, "CP-001", "offline-1", 3)

	tampered := records[1]
	tampered.AmountMinor += 1000
	if err := tampered.Verify(publicKey); !errors.Is(err, ErrSignature) {
		t.Fatalf("tampered amount error = %v, want ErrSignature", err)
	}

	broken := records[1]
	broken.PrevHash[0] ^= 0xff
	broken, err := broken.Sign(privateKey)
	if err != nil {
		t.Fatal(err)
	}
	if _, err := VerifyOfflineChain([]OfflineRecord{records[0], broken}, publicKey); !errors.Is(err, ErrChainBroken) {
		t.Fatalf("re-signed broken link error = %v, want ErrChainBroken", err)
	}
}

func TestOfflineVerifierRejectsReplayAndSequenceGaps(t *testing.T) {
	publicKey, _, records := buildTestChain(t, "CP-001", "offline-1", 4)
	registry := NewDeviceKeyRegistry()
	if err := registry.Register("CP-001", publicKey); err != nil {
		t.Fatal(err)
	}
	store := NewMemoryReplayStore()
	verifier, err := NewOfflineVerifier(registry, store)
	if err != nil {
		t.Fatal(err)
	}

	head, err := verifier.VerifyBatch(records[:2])
	if err != nil {
		t.Fatal(err)
	}
	if head.Sequence != 2 {
		t.Fatalf("head sequence = %d, want 2", head.Sequence)
	}
	if _, err := verifier.VerifyBatch(records[:1]); !errors.Is(err, ErrReplay) {
		t.Fatalf("replay error = %v, want ErrReplay", err)
	}
	if _, err := verifier.VerifyRecord(records[3]); !errors.Is(err, ErrSequence) {
		t.Fatalf("sequence gap error = %v, want ErrSequence", err)
	}
	if _, err := verifier.VerifyRecord(records[2]); err != nil {
		t.Fatalf("next sequence failed: %v", err)
	}
}

func TestOfflineVerifierBatchIsAtomic(t *testing.T) {
	publicKey, _, records := buildTestChain(t, "CP-001", "offline-1", 2)
	registry := NewDeviceKeyRegistry()
	if err := registry.Register("CP-001", publicKey); err != nil {
		t.Fatal(err)
	}
	store := NewMemoryReplayStore()
	verifier, err := NewOfflineVerifier(registry, store)
	if err != nil {
		t.Fatal(err)
	}

	tampered := records[1]
	tampered.MeterStopWh++
	if _, err := verifier.VerifyBatch([]OfflineRecord{records[0], tampered}); !errors.Is(err, ErrSignature) {
		t.Fatalf("tampered batch error = %v, want ErrSignature", err)
	}
	if head, ok, err := store.Load("offline-1"); err != nil || ok {
		t.Fatalf("replay cursor advanced after failed batch: head=%+v ok=%v err=%v", head, ok, err)
	}
	if _, err := verifier.VerifyBatch(records); err != nil {
		t.Fatalf("valid batch after failed batch was rejected: %v", err)
	}
}

func TestOfflineVerifierRequiresRegisteredKeyAndMatchingDevice(t *testing.T) {
	_, _, records := buildTestChain(t, "CP-001", "offline-1", 1)
	registry := NewDeviceKeyRegistry()
	store := NewMemoryReplayStore()
	verifier, err := NewOfflineVerifier(registry, store)
	if err != nil {
		t.Fatal(err)
	}
	if _, err := verifier.VerifyRecord(records[0]); !errors.Is(err, ErrUnknownDeviceKey) {
		t.Fatalf("unregistered key error = %v, want ErrUnknownDeviceKey", err)
	}

	publicKey, _, _ := buildTestChain(t, "CP-001", "offline-1", 1)
	if err := registry.Register("CP-001", publicKey); err != nil {
		t.Fatal(err)
	}
	if _, err := verifier.VerifyRecord(records[0]); !errors.Is(err, ErrSignature) {
		t.Fatalf("wrong registered key error = %v, want ErrSignature", err)
	}
}

func TestOfflineVerifierRejectsGenesisWithNonZeroAnchor(t *testing.T) {
	publicKey, privateKey, records := buildTestChain(t, "CP-001", "offline-1", 1)
	record := records[0]
	record.PrevHash[0] = 1
	record, err := record.Sign(privateKey)
	if err != nil {
		t.Fatal(err)
	}
	registry := NewDeviceKeyRegistry()
	if err := registry.Register("CP-001", publicKey); err != nil {
		t.Fatal(err)
	}
	verifier, err := NewOfflineVerifier(registry, NewMemoryReplayStore())
	if err != nil {
		t.Fatal(err)
	}
	if _, err := verifier.VerifyRecord(record); !errors.Is(err, ErrChainBroken) {
		t.Fatalf("non-zero genesis error = %v, want ErrChainBroken", err)
	}
}

func TestOfflineVerifierReportsStoreFailure(t *testing.T) {
	publicKey, _, records := buildTestChain(t, "CP-001", "offline-1", 1)
	registry := NewDeviceKeyRegistry()
	if err := registry.Register("CP-001", publicKey); err != nil {
		t.Fatal(err)
	}
	verifier, err := NewOfflineVerifier(registry, failingReplayStore{})
	if err != nil {
		t.Fatal(err)
	}
	if _, err := verifier.VerifyRecord(records[0]); !errors.Is(err, ErrReplayStore) {
		t.Fatalf("store failure error = %v, want ErrReplayStore", err)
	}
}

func TestDeviceKeyRegistryRequiresOldKeyForRotation(t *testing.T) {
	oldPublic, oldPrivate, err := ed25519.GenerateKey(rand.Reader)
	if err != nil {
		t.Fatal(err)
	}
	newPublic, _, err := ed25519.GenerateKey(rand.Reader)
	if err != nil {
		t.Fatal(err)
	}
	registry := NewDeviceKeyRegistry()
	if err := registry.Register("CP-001", oldPublic); err != nil {
		t.Fatal(err)
	}
	message, err := DeviceKeyRotationMessage("CP-001", newPublic)
	if err != nil {
		t.Fatal(err)
	}
	badProof := make([]byte, ed25519.SignatureSize)
	if err := registry.Rotate("CP-001", newPublic, badProof); !errors.Is(err, ErrSignature) {
		t.Fatalf("bad rotation proof error = %v, want ErrSignature", err)
	}
	proof := ed25519.Sign(oldPrivate, message)
	if err := registry.Rotate("CP-001", newPublic, proof); err != nil {
		t.Fatal(err)
	}
	key, err := registry.Key("CP-001")
	if err != nil {
		t.Fatal(err)
	}
	if string(key) != string(newPublic) {
		t.Fatal("key registry did not adopt the proven replacement key")
	}
}

func TestOfflineKeyCanBePinnedFromDeviceCertificate(t *testing.T) {
	now := time.Date(2026, 12, 4, 12, 0, 0, 0, time.UTC)
	root, rootKey := makeRootCA(t, now.Add(-time.Hour), now.Add(48*time.Hour))
	ca, err := NewCertificateAuthorityWithClock(root, rootKey, func() time.Time { return now })
	if err != nil {
		t.Fatal(err)
	}
	publicKey, privateKey, err := ed25519.GenerateKey(rand.Reader)
	if err != nil {
		t.Fatal(err)
	}
	issued, err := ca.IssueCSR(makeCSR(t, "CP-001", privateKey), "CP-001", 24*time.Hour)
	if err != nil {
		t.Fatal(err)
	}

	registry := NewDeviceKeyRegistry()
	if err := registry.RegisterFromCertificate("CP-001", issued.DER, ca.RootPool(), now); err != nil {
		t.Fatal(err)
	}
	builder, err := NewOfflineChainBuilder("CP-001", "offline-1", privateKey)
	if err != nil {
		t.Fatal(err)
	}
	record, err := builder.Append(OfflineTransaction{
		TransactionID: "TX-1",
		StartedAt:     now,
		EndedAt:       now.Add(time.Hour),
		MeterStartWh:  0,
		MeterStopWh:   1000,
		AmountMinor:   100,
		Currency:      "CNY",
	})
	if err != nil {
		t.Fatal(err)
	}
	verifier, err := NewOfflineVerifier(registry, NewMemoryReplayStore())
	if err != nil {
		t.Fatal(err)
	}
	if _, err := verifier.VerifyRecord(record); err != nil {
		t.Fatalf("certificate-pinned offline record failed: %v", err)
	}
	if !publicKey.Equal(registryKey(t, registry, "CP-001")) {
		t.Fatal("registry did not use the certificate public key")
	}
}

func TestOfflineRecordValidationRejectsMalformedBillingData(t *testing.T) {
	_, _, records := buildTestChain(t, "CP-001", "offline-1", 1)
	tests := []struct {
		name   string
		mutate func(*OfflineRecord)
	}{
		{"zero version", func(record *OfflineRecord) { record.Version = 0 }},
		{"empty chain", func(record *OfflineRecord) { record.ChainID = "" }},
		{"zero sequence", func(record *OfflineRecord) { record.Sequence = 0 }},
		{"reversed interval", func(record *OfflineRecord) { record.EndedAtUnix = record.StartedAtUnix - 1 }},
		{"negative amount", func(record *OfflineRecord) { record.AmountMinor = -1 }},
		{"lowercase currency", func(record *OfflineRecord) { record.Currency = "cny" }},
	}
	for _, test := range tests {
		t.Run(test.name, func(t *testing.T) {
			record := records[0]
			test.mutate(&record)
			if err := record.Validate(); err == nil {
				t.Fatal("malformed record passed validation")
			}
		})
	}
}

type failingReplayStore struct{}

func (failingReplayStore) Load(string) (ChainHead, bool, error) {
	return ChainHead{}, false, nil
}

func (failingReplayStore) Save(ChainHead) error {
	return errors.New("storage unavailable")
}

func registryKey(t *testing.T, registry *DeviceKeyRegistry, deviceID string) ed25519.PublicKey {
	t.Helper()
	key, err := registry.Key(deviceID)
	if err != nil {
		t.Fatal(err)
	}
	return key
}
