package registry_test

import (
	"bytes"
	"fmt"
	"runtime"
	"strings"
	"sync"
	"testing"
	"time"

	"prescreen.local/ps-22850fc754/registry"
)

func TestConcurrentUploadsAndGCCompetition(t *testing.T) {
	r := registry.NewRegistry(registry.WithGraceWindow(time.Hour))

	stopGC := make(chan struct{})
	var gcWait sync.WaitGroup
	gcWait.Add(1)
	go func() {
		defer gcWait.Done()
		for {
			select {
			case <-stopGC:
				return
			default:
			}
			if _, err := r.RunGC(testContext); err != nil {
				t.Errorf("concurrent GC failed: %v", err)
				return
			}
		}
	}()

	longSession, err := r.BeginUpload(testContext, "concurrent/long")
	if err != nil {
		close(stopGC)
		gcWait.Wait()
		t.Fatalf("Begin long upload: %v", err)
	}
	longPayload := []byte("long-lived-active-upload-session-payload")
	if _, err := r.WriteUpload(longSession.ID, longPayload); err != nil {
		close(stopGC)
		gcWait.Wait()
		t.Fatalf("Write long upload: %v", err)
	}

	const workers = 16
	const writesPerWorker = 12
	var uploadWait sync.WaitGroup
	var resultMu sync.Mutex
	expected := make(map[registry.Digest][]byte)

	for worker := 0; worker < workers; worker++ {
		uploadWait.Add(1)
		go func(worker int) {
			defer uploadWait.Done()
			repository := fmt.Sprintf("concurrent/%02d", worker%8)
			for write := 0; write < writesPerWorker; write++ {
				padding := strings.Repeat("x", (worker+write)%16)
				payload := []byte(fmt.Sprintf("worker=%02d write=%02d %s", worker, write, padding))

				session, err := r.BeginUpload(testContext, repository)
				if err != nil {
					t.Errorf("BeginUpload worker=%d write=%d: %v", worker, write, err)
					return
				}
				if _, err := r.WriteUpload(session.ID, payload); err != nil {
					t.Errorf("WriteUpload worker=%d write=%d: %v", worker, write, err)
					return
				}
				if (worker+write)%4 == 0 {
					runtime.Gosched()
				}
				digest, err := r.CompleteUpload(testContext, session.ID, digestFor(payload))
				if err != nil {
					t.Errorf("CompleteUpload worker=%d write=%d: %v", worker, write, err)
					return
				}

				resultMu.Lock()
				expected[digest] = append([]byte(nil), payload...)
				resultMu.Unlock()
			}
		}(worker)
	}

	uploadWait.Wait()
	close(stopGC)
	gcWait.Wait()

	activeReport, err := r.RunGC(testContext)
	if err != nil {
		t.Fatalf("GC after upload storm: %v", err)
	}
	if !containsString(activeReport.Mark.ProtectedUploads, longSession.ID) {
		t.Fatalf("long active session not protected by deterministic GC: %v", activeReport.Mark.ProtectedUploads)
	}
	info, ok := r.GetUpload(longSession.ID)
	if !ok || info.Status != registry.UploadActive {
		t.Fatalf("long session state = %+v ok=%v", info, ok)
	}

	longDigest, err := r.CompleteUpload(testContext, longSession.ID, digestFor(longPayload))
	if err != nil {
		t.Fatalf("Complete long session after GC storm: %v", err)
	}

	finalReport, err := r.RunGC(testContext)
	if err != nil {
		t.Fatalf("final GC: %v", err)
	}
	if len(finalReport.Deleted) != 0 {
		t.Fatalf("GC deleted concurrently uploaded protected blobs: %v", finalReport.Deleted)
	}

	resultMu.Lock()
	defer resultMu.Unlock()
	if len(expected) != workers*writesPerWorker {
		t.Fatalf("unique completed digests = %d, want %d", len(expected), workers*writesPerWorker)
	}
	for digest, payload := range expected {
		data, exists := r.BlobData(digest)
		if !exists {
			t.Errorf("concurrent blob %s missing after GC", digest)
			continue
		}
		if !bytes.Equal(data, payload) {
			t.Errorf("blob %s content changed or was corrupted", digest)
		}
	}
	longData, ok := r.BlobData(longDigest)
	if !ok || !bytes.Equal(longData, longPayload) {
		t.Fatalf("long session blob missing or corrupted: ok=%v", ok)
	}
}
