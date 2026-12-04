package saga

import (
	"bufio"
	"bytes"
	"encoding/json"
	"fmt"
	"io"
	"os"
	"sync"
	"time"
)

// RecordType identifies the kind of a Saga Execution Log record.
type RecordType string

const (
	// RecSagaStarted is written once when a saga instance begins.
	RecSagaStarted RecordType = "SAGA_STARTED"
	// RecSagaCompensating is written once before the compensation phase starts.
	RecSagaCompensating RecordType = "SAGA_COMPENSATING"
	// RecSagaCompleted is the terminal marker for a successful forward run.
	RecSagaCompleted RecordType = "SAGA_COMPLETED"
	// RecSagaCompensated is the terminal marker for a rolled-back saga.
	RecSagaCompensated RecordType = "SAGA_COMPENSATED"
	// RecStepStarted is the write-ahead intent record written BEFORE an action call.
	RecStepStarted RecordType = "STEP_STARTED"
	// RecStepSucceeded is written after an action returns nil.
	RecStepSucceeded RecordType = "STEP_SUCCEEDED"
	// RecStepFailed is written after an action returns an error.
	RecStepFailed RecordType = "STEP_FAILED"
)

// Phase selects the forward action or the compensation action of a step.
type Phase string

const (
	PhaseForward    Phase = "forward"
	PhaseCompensate Phase = "compensate"
)

// Record is one append-only entry of the Saga Execution Log. Every state
// transition of the state machine is represented by a Record; the log is the
// single source of truth used for crash recovery.
type Record struct {
	// Seq is the monotonic sequence number assigned by the engine.
	Seq uint64 `json:"seq"`
	// SagaID is the saga instance this record belongs to.
	SagaID SagaID `json:"saga_id"`
	// StepID identifies the DAG step; empty for saga-level markers.
	StepID StepID `json:"step_id,omitempty"`
	// Type is the record kind.
	Type RecordType `json:"type"`
	// Phase is forward or compensate for STEP_* records.
	Phase Phase `json:"phase,omitempty"`
	// Attempt is the 1-based attempt number within (saga, step, phase).
	Attempt int `json:"attempt,omitempty"`
	// IdemKey is the deterministic idempotency key for (sagaID, stepID, phase).
	IdemKey string `json:"idem_key,omitempty"`
	// Error carries the failure message for STEP_FAILED records.
	Error string `json:"error,omitempty"`
	// Uncertain marks a STEP_FAILED whose outcome is ambiguous (cancellation,
	// timeout or ErrOutcomeUnknown): the remote effect may have committed.
	Uncertain bool `json:"uncertain,omitempty"`
	// Timestamp is the UTC wall-clock time at which the record was written.
	Timestamp time.Time `json:"timestamp"`
}

// IdempotencyKey returns the deterministic key for an action invocation.
// The key depends only on (sagaID, stepID, phase), so every retry and every
// crash replay of the same logical action reuses the exact same key. Downstream
// services deduplicate effects on this key to prevent double charges and
// double compensations after network timeouts or orchestrator restarts.
func IdempotencyKey(sagaID SagaID, stepID StepID, phase Phase) string {
	return "saga-idem-v1|" + string(sagaID) + "|" + string(stepID) + "|" + string(phase)
}

// ExecutionLog is the durable write-ahead log abstraction. Implementations must
// make Append durable before returning (the intent record must survive a
// crash) and must return records in append order.
type ExecutionLog interface {
	Append(record Record) error
	Records() ([]Record, error)
	Close() error
}

// FileLog is an append-only JSON-lines WAL backed by a single file. Every
// Append is followed by fsync so that STEP_STARTED intents are durable before
// the corresponding action is invoked. A trailing torn line (a partial write
// left by a crash) is ignored while scanning, which makes recovery safe from
// an arbitrarily truncated tail.
type FileLog struct {
	mu   sync.Mutex
	path string
	file *os.File
}

// OpenFileLog opens (creating if needed) the JSON-lines WAL at path.
func OpenFileLog(path string) (*FileLog, error) {
	file, err := os.OpenFile(path, os.O_CREATE|os.O_RDWR|os.O_APPEND, 0o644)
	if err != nil {
		return nil, fmt.Errorf("saga: open execution log %q: %w", path, err)
	}
	// Repair a torn tail left by a crash mid-write: drop the incomplete last
	// line so that subsequent appends start on a clean line boundary.
	if err := repairTornTail(file); err != nil {
		_ = file.Close()
		return nil, fmt.Errorf("saga: repair execution log %q: %w", path, err)
	}
	return &FileLog{path: path, file: file}, nil
}

// repairTornTail truncates any trailing partial line (bytes after the last
// newline). A file ending with '\n' is already clean.
func repairTornTail(file *os.File) error {
	info, err := file.Stat()
	if err != nil {
		return err
	}
	size := info.Size()
	if size == 0 {
		return nil
	}
	lastByte := make([]byte, 1)
	if _, err := file.ReadAt(lastByte, size-1); err != nil {
		return err
	}
	if lastByte[0] == '\n' {
		return nil
	}

	const chunkSize = 4096
	offset := size
	for offset > 0 {
		start := offset - chunkSize
		if start < 0 {
			start = 0
		}
		buf := make([]byte, offset-start)
		if _, err := file.ReadAt(buf, start); err != nil && err != io.EOF {
			return err
		}
		if idx := bytes.LastIndexByte(buf, '\n'); idx >= 0 {
			return file.Truncate(start + int64(idx) + 1)
		}
		offset = start
	}
	return file.Truncate(0)
}

// Path returns the backing file path.
func (l *FileLog) Path() string { return l.path }

// Append appends one JSON record line and fsyncs the file.
func (l *FileLog) Append(record Record) error {
	l.mu.Lock()
	defer l.mu.Unlock()

	data, err := json.Marshal(record)
	if err != nil {
		return fmt.Errorf("saga: encode log record: %w", err)
	}
	data = append(data, '\n')
	if _, err := l.file.Write(data); err != nil {
		return fmt.Errorf("saga: write log record: %w", err)
	}
	if err := l.file.Sync(); err != nil {
		return fmt.Errorf("saga: fsync log: %w", err)
	}
	return nil
}

// Records returns all fully written records in append order. A malformed
// trailing line is treated as a torn write and discarded.
func (l *FileLog) Records() ([]Record, error) {
	l.mu.Lock()
	defer l.mu.Unlock()

	if _, err := l.file.Seek(0, io.SeekStart); err != nil {
		return nil, fmt.Errorf("saga: seek log: %w", err)
	}
	defer l.file.Seek(0, io.SeekEnd)

	var records []Record
	scanner := bufio.NewScanner(l.file)
	scanner.Buffer(make([]byte, 0, 64*1024), 4*1024*1024)
	for scanner.Scan() {
		line := bytes.TrimSpace(scanner.Bytes())
		if len(line) == 0 {
			continue
		}
		var record Record
		if err := json.Unmarshal(line, &record); err != nil {
			// Torn/truncated tail: every earlier record is intact.
			break
		}
		records = append(records, record)
	}
	if err := scanner.Err(); err != nil {
		return nil, fmt.Errorf("saga: scan log: %w", err)
	}
	return records, nil
}

// Close closes the underlying file.
func (l *FileLog) Close() error {
	l.mu.Lock()
	defer l.mu.Unlock()
	return l.file.Close()
}

// MemoryLog is an in-memory ExecutionLog useful for unit tests and embedders
// that supply their own durable store. It is safe for concurrent use.
type MemoryLog struct {
	mu      sync.Mutex
	records []Record
}

// NewMemoryLog creates an empty in-memory log.
func NewMemoryLog() *MemoryLog { return &MemoryLog{} }

// Append stores a copy of the record.
func (l *MemoryLog) Append(record Record) error {
	l.mu.Lock()
	defer l.mu.Unlock()
	l.records = append(l.records, record)
	return nil
}

// Records returns a copy of all records in append order.
func (l *MemoryLog) Records() ([]Record, error) {
	l.mu.Lock()
	defer l.mu.Unlock()
	out := make([]Record, len(l.records))
	copy(out, l.records)
	return out, nil
}

// Close is a no-op for MemoryLog.
func (l *MemoryLog) Close() error { return nil }
