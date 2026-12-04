package registry_test

import (
	"testing"
	"time"

	"prescreen.local/ps-22850fc754/registry"
)

func TestUploadSessionsAndGraceWindowProtectUntaggedBlobs(t *testing.T) {
	clock := newMutableClock(time.Unix(1700000000, 0))
	r := registry.NewRegistry(
		registry.WithGraceWindow(time.Minute),
		registry.WithClock(clock.Now),
	)
	repository := "grace/repo"

	oldData := []byte("old-untagged-blob")
	oldDigest := putBlob(t, r, repository, oldData, registry.MediaTypeOctetStream)
	clock.Advance(2 * time.Minute)

	oldReport, err := r.RunGC(testContext)
	if err != nil {
		t.Fatalf("GC after grace expiry: %v", err)
	}
	assertBlobExists(t, r, oldDigest, false)
	if !containsDigest(oldReport.DeletedBlobs, oldDigest) {
		t.Fatalf("expired grace blob not swept: %v", oldReport.DeletedBlobs)
	}

	session, err := r.BeginUpload(testContext, repository)
	if err != nil {
		t.Fatalf("BeginUpload: %v", err)
	}
	if _, err := r.WriteUpload(session.ID, []byte("fresh-")); err != nil {
		t.Fatalf("Write first chunk: %v", err)
	}
	if _, err := r.WriteUpload(session.ID, []byte("blob")); err != nil {
		t.Fatalf("Write second chunk: %v", err)
	}
	freshData := []byte("fresh-blob")
	freshDigest, err := r.CompleteUpload(testContext, session.ID, digestFor(freshData))
	if err != nil {
		t.Fatalf("CompleteUpload chunked: %v", err)
	}
	if freshDigest != digestFor([]byte("fresh-blob")) {
		t.Fatalf("chunked digest = %s", freshDigest)
	}

	freshReport, err := r.RunGC(testContext)
	if err != nil {
		t.Fatalf("GC within grace: %v", err)
	}
	assertBlobExists(t, r, freshDigest, true)
	if !containsDigest(freshReport.Mark.ProtectedGrace, freshDigest) {
		t.Fatalf("fresh blob missing from grace roots: %v", freshReport.Mark.ProtectedGrace)
	}

	activeSession, err := r.BeginUpload(testContext, repository)
	if err != nil {
		t.Fatalf("Begin active upload: %v", err)
	}
	activeData := []byte("active-partial-bytes")
	if _, err := r.WriteUpload(activeSession.ID, activeData); err != nil {
		t.Fatalf("Write active chunk: %v", err)
	}
	activeReport, err := r.RunGC(testContext)
	if err != nil {
		t.Fatalf("GC with active session: %v", err)
	}
	if !containsString(activeReport.Mark.ProtectedUploads, activeSession.ID) {
		t.Fatalf("active session %s not protected: %v", activeSession.ID, activeReport.Mark.ProtectedUploads)
	}
	info, ok := r.GetUpload(activeSession.ID)
	if !ok || info.Status != registry.UploadActive || info.Size != int64(len(activeData)) {
		t.Fatalf("active session snapshot = %+v ok=%v", info, ok)
	}

	clock.Advance(2 * time.Minute)
	activeDigest, err := r.CompleteUpload(testContext, activeSession.ID, digestFor(activeData))
	if err != nil {
		t.Fatalf("Complete active session: %v", err)
	}
	completionReport, err := r.RunGC(testContext)
	if err != nil {
		t.Fatalf("GC after active completion: %v", err)
	}
	assertBlobExists(t, r, freshDigest, false)
	assertBlobExists(t, r, activeDigest, true)
	if !containsDigest(completionReport.Mark.ProtectedGrace, activeDigest) {
		t.Fatalf("completed active upload missing grace protection: %v", completionReport.Mark.ProtectedGrace)
	}

	clock.Advance(2 * time.Minute)
	finalReport, err := r.RunGC(testContext)
	if err != nil {
		t.Fatalf("final GC: %v", err)
	}
	assertBlobExists(t, r, activeDigest, false)
	if !containsDigest(finalReport.DeletedBlobs, activeDigest) {
		t.Fatalf("expired completed upload not swept: %v", finalReport.DeletedBlobs)
	}

	abortSession, err := r.BeginUpload(testContext, repository)
	if err != nil {
		t.Fatalf("Begin abort session: %v", err)
	}
	if _, err := r.WriteUpload(abortSession.ID, []byte("discarded")); err != nil {
		t.Fatalf("Write abort session: %v", err)
	}
	if err := r.AbortUpload(abortSession.ID); err != nil {
		t.Fatalf("AbortUpload: %v", err)
	}
	if _, ok := r.GetUpload(abortSession.ID); ok {
		t.Fatal("aborted session remains in upload index")
	}
}

func containsString(values []string, wanted string) bool {
	for _, value := range values {
		if value == wanted {
			return true
		}
	}
	return false
}
