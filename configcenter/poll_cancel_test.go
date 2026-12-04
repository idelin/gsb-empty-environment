package configcenter

import (
	"context"
	"errors"
	"testing"
	"time"
)

func TestPollContextCancelUnregistersWatcher(t *testing.T) {
	c := NewCenter("shop")
	if err := c.CreateNamespace("app"); err != nil {
		t.Fatal(err)
	}
	mustNoErr(t, c.PutApp("app", "k", "v1"))

	ctx, cancel := context.WithCancel(context.Background())
	done := make(chan error, 1)
	go func() {
		_, err := c.Poll(ctx, PollRequest{
			Instance: Instance{InstanceID: "i-cancel"},
			Vector:   map[string]string{"app": "rel-1"},
			Timeout:  10 * time.Second,
		})
		done <- err
	}()
	waitForWaitingCount(t, c, 1, 2*time.Second)

	cancel()
	select {
	case err := <-done:
		if !errors.Is(err, context.Canceled) {
			t.Fatalf("取消后 Poll 应返回 context.Canceled，got %v", err)
		}
	case <-time.After(2 * time.Second):
		t.Fatal("context 取消后 Poll 未及时返回")
	}
	waitForWaitingCount(t, c, 0, 2*time.Second)
}
