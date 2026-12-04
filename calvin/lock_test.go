package calvin

import (
	"testing"
	"time"
)

// await 在短时限内等待锁授予，超时则令测试失败，避免死锁时测试永久挂起。
func await(t *testing.T, ch <-chan struct{}, name string) {
	t.Helper()
	if ch == nil {
		t.Fatalf("%s: nil grant channel", name)
	}
	select {
	case <-ch:
	case <-time.After(2 * time.Second):
		t.Fatalf("%s: lock not granted", name)
	}
}

// blocked 判断授予通道在短时间内保持未关闭（即锁仍在排队等待）。
func blocked(t *testing.T, ch <-chan struct{}, name string) {
	t.Helper()
	select {
	case <-ch:
		t.Fatalf("%s: expected request to stay queued but it was granted", name)
	case <-time.After(60 * time.Millisecond):
	}
}

func TestLockManager_FIFOSGroupNoBypass(t *testing.T) {
	lm := NewLockManager()
	const key = "k"

	// 按全局全序入队：S1, S2, X3, S4, X5。
	s1 := lm.Enqueue("t1", key, ModeShared)
	s2 := lm.Enqueue("t2", key, ModeShared)
	x3 := lm.Enqueue("t3", key, ModeExclusive)
	s4 := lm.Enqueue("t4", key, ModeShared)
	x5 := lm.Enqueue("t5", key, ModeExclusive)

	// 队首连续 S 锁成组并发授予。
	await(t, s1, "S1")
	await(t, s2, "S2")
	// X3 必须等待 S 组释放，其后的 S4 绝不允许越过 X3 插队。
	blocked(t, x3, "X3 while S holders active")
	blocked(t, s4, "S4 must not bypass queued X3")
	blocked(t, x5, "X5 queued behind X3")

	// 释放一个 S 持有者后 S 组仍未清空，X3 继续等待。
	lm.Release("t1", key)
	blocked(t, x3, "X3 while t2 still holds S")
	blocked(t, s4, "S4 still blocked by X3")

	// S 组全部释放，X3 独占授予，S4/X5 继续等待。
	lm.Release("t2", key)
	await(t, x3, "X3 after S group drained")
	blocked(t, s4, "S4 waits while X3 held")
	blocked(t, x5, "X5 waits while X3 held")

	lm.Release("t3", key)
	// X3 释放后 S4 单独成为队首 S 组并授予，X5 等待。
	await(t, s4, "S4 at S-group head")
	blocked(t, x5, "X5 waits while S4 held")

	lm.Release("t4", key)
	await(t, x5, "X5 after S4 released")
	lm.Release("t5", key)

	if pending := lm.PendingKeys("t5"); len(pending) != 0 {
		t.Fatalf("queue not drained after release: %v", pending)
	}
}

func TestLockManager_ExclusiveSerializes(t *testing.T) {
	lm := NewLockManager()
	const key = "acct"

	x1 := lm.Enqueue("a", key, ModeExclusive)
	x2 := lm.Enqueue("b", key, ModeExclusive)
	await(t, x1, "first X")
	blocked(t, x2, "second X serialized")

	lm.Release("a", key)
	await(t, x2, "second X after release")
	lm.Release("b", key)
}

func TestLockManager_ReleaseAllAcrossKeys(t *testing.T) {
	lm := NewLockManager()
	g1 := lm.Enqueue("tx", "k1", ModeExclusive)
	g2 := lm.Enqueue("tx", "k2", ModeShared)
	await(t, g1, "k1")
	await(t, g2, "k2")

	waiter := lm.Enqueue("w", "k1", ModeExclusive)
	blocked(t, waiter, "waiter before ReleaseAll")
	lm.ReleaseAll("tx")
	await(t, waiter, "waiter after ReleaseAll")
	lm.ReleaseAll("w")

	if len(lm.PendingKeys("w")) != 0 {
		t.Fatal("expected empty queues after ReleaseAll")
	}
}

func TestLockManager_DuplicateEnqueueRejected(t *testing.T) {
	lm := NewLockManager()
	first := lm.Enqueue("tx", "k", ModeShared)
	dup := lm.Enqueue("tx", "k", ModeShared)
	await(t, first, "first request")
	if dup != nil {
		t.Fatal("duplicate enqueue for same txn/key must return nil")
	}
	lm.ReleaseAll("tx")
}
