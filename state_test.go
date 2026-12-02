package vrrp

import (
	"errors"
	"net"
	"testing"
	"time"
)

func testConfig(vrid, priority uint8, interval time.Duration, primary string) Config {
	vip := "10.0.0.10"
	if primary != "" && net.ParseIP(primary).To4() == nil {
		vip = "2001:db8::10"
	}
	return Config{
		VRID:                  vrid,
		Priority:              priority,
		AdvertisementInterval: interval,
		PreemptMode:           true,
		VirtualIPs:            []net.IP{net.ParseIP(vip)},
		PrimaryIP:             net.ParseIP(primary),
	}
}

func newStartedInstance(t *testing.T, cfg Config, now time.Time) (*Instance, []Action) {
	t.Helper()
	v, err := NewInstance(cfg)
	if err != nil {
		t.Fatalf("NewInstance: %v", err)
	}
	actions, err := v.Start(now)
	if err != nil {
		t.Fatalf("Start: %v", err)
	}
	return v, actions
}

func sentPacket(t *testing.T, actions []Action) *Packet {
	t.Helper()
	for _, a := range actions {
		if a.Type == ActionSendAdvertisement {
			if a.Packet == nil {
				t.Fatal("send action has nil packet")
			}
			return a.Packet
		}
	}
	t.Fatal("no send-advertisement action")
	return nil
}

func hasAction(actions []Action, typ ActionType) bool {
	for _, a := range actions {
		if a.Type == typ {
			return true
		}
	}
	return false
}

func testAdvertisement(t *testing.T, vrid, priority uint8, interval time.Duration, source string) *Packet {
	t.Helper()
	addr := "10.0.0.1"
	if net.ParseIP(source).To4() == nil {
		addr = "2001:db8::1"
	}
	p, err := NewAdvertisement(vrid, priority, interval, net.ParseIP(addr))
	if err != nil {
		t.Fatalf("test advertisement: %v", err)
	}
	return p
}

func TestTimerFormulaUsesCentiseconds(t *testing.T) {
	tests := []struct {
		priority   uint8
		intervalCS uint16
		skewCS     uint16
		downCS     uint16
	}{
		{priority: 100, intervalCS: 100, skewCS: 60, downCS: 360},
		{priority: 200, intervalCS: 100, skewCS: 21, downCS: 321},
		{priority: 150, intervalCS: 20, skewCS: 8, downCS: 68},
		{priority: 254, intervalCS: 1, skewCS: 0, downCS: 3},
		{priority: 1, intervalCS: 4095, skewCS: 4079, downCS: 16364},
	}
	for _, tc := range tests {
		if got := SkewTimeCentiseconds(tc.priority, tc.intervalCS); got != tc.skewCS {
			t.Errorf("SkewTime(%d,%d) = %d, want %d", tc.priority, tc.intervalCS, got, tc.skewCS)
		}
		if got := MasterDownIntervalCentiseconds(tc.priority, tc.intervalCS); got != tc.downCS {
			t.Errorf("MasterDownInterval(%d,%d) = %d, want %d", tc.priority, tc.intervalCS, got, tc.downCS)
		}
	}

	if got := SkewTime(100, time.Second); got != 600*time.Millisecond {
		t.Fatalf("SkewTime duration = %s, want 600ms", got)
	}
	if got := MasterDownInterval(100, time.Second); got != 3600*time.Millisecond {
		t.Fatalf("MasterDownInterval duration = %s, want 3.6s", got)
	}
}

func TestInitializeOwnerBecomesMaster(t *testing.T) {
	now := time.Unix(1000, 0)
	cfg := testConfig(1, PriorityOwner, 100*time.Millisecond, "10.0.0.2")
	cfg.PreemptMode = false
	v, actions := newStartedInstance(t, cfg, now)

	if v.State() != Master {
		t.Fatalf("owner state = %s, want Master", v.State())
	}
	if !v.IsAddressOwner() {
		t.Fatal("priority 255 was not recognized as address owner")
	}
	if !v.AcceptsVirtualAddresses() {
		t.Fatal("address owner must accept its virtual addresses even with Accept_Mode=false")
	}
	if !hasAction(actions, ActionTransitionToMaster) || !hasAction(actions, ActionSendAdvertisement) {
		t.Fatalf("owner start actions = %v", actions)
	}
	if got := sentPacket(t, actions).Priority; got != PriorityOwner {
		t.Fatalf("owner advertisement priority = %d", got)
	}
	deadline, ok := v.AdvertisementDeadline()
	if !ok || !deadline.Equal(now.Add(100*time.Millisecond)) {
		t.Fatalf("advertisement deadline = %s, %v", deadline, ok)
	}
}

func TestBackupDynamicMasterDownInterval(t *testing.T) {
	now := time.Unix(1000, 0)
	cfg := testConfig(7, 50, time.Second, "10.0.0.2")
	cfg.PreemptMode = true
	v, _ := newStartedInstance(t, cfg, now)
	if v.State() != Backup {
		t.Fatalf("state = %s, want Backup", v.State())
	}

	// The peer's 25cs interval, not the local 100cs interval, drives the
	// recomputation: Skew = (256-50)*25/256 = 20cs.
	ad := testAdvertisement(t, 7, 100, 250*time.Millisecond, "10.0.0.3")
	if _, err := v.HandlePacket(ad, net.ParseIP("10.0.0.3"), now); err != nil {
		t.Fatalf("HandlePacket: %v", err)
	}
	if got, want := v.MasterAdverInterval(), 250*time.Millisecond; got != want {
		t.Fatalf("Master_Adver_Interval = %s, want %s", got, want)
	}
	if got, want := v.SkewTime(), 200*time.Millisecond; got != want {
		t.Fatalf("Skew_Time = %s, want %s", got, want)
	}
	if got, want := v.MasterDownInterval(), 950*time.Millisecond; got != want {
		t.Fatalf("Master_Down_Interval = %s, want %s", got, want)
	}
	deadline, _ := v.MasterDownDeadline()
	if want := now.Add(950 * time.Millisecond); !deadline.Equal(want) {
		t.Fatalf("Master_Down_Timer deadline = %s, want %s", deadline, want)
	}
	if got := v.Tick(now.Add(949 * time.Millisecond)); len(got) != 0 {
		t.Fatalf("premature tick produced actions: %v", got)
	}
	actions := v.Tick(now.Add(950 * time.Millisecond))
	if v.State() != Master || !hasAction(actions, ActionSendAdvertisement) {
		t.Fatalf("tick at deadline: state=%s actions=%v", v.State(), actions)
	}
}

func TestNonPreemptiveBackupNeverPreempts(t *testing.T) {
	now := time.Unix(1000, 0)
	cfg := testConfig(3, 200, 200*time.Millisecond, "10.0.0.2")
	cfg.PreemptMode = false
	v, _ := newStartedInstance(t, cfg, now)

	ad := testAdvertisement(t, 3, 100, 200*time.Millisecond, "10.0.0.3")
	actions, err := v.HandlePacket(ad, net.ParseIP("10.0.0.3"), now)
	if err != nil {
		t.Fatal(err)
	}
	if v.State() != Backup {
		t.Fatalf("non-preemptive backup changed state to %s on lower-priority advertisement", v.State())
	}
	if len(actions) != 0 {
		t.Fatalf("non-preemptive backup emitted actions: %v", actions)
	}

	down := v.MasterDownInterval()
	if want := time.Duration(3*20+4) * Centisecond; down != want {
		t.Fatalf("Master_Down_Interval = %s, want %s", down, want)
	}
	deadline, _ := v.MasterDownDeadline()
	if want := now.Add(down); !deadline.Equal(want) {
		t.Fatalf("deadline = %s, want %s", deadline, want)
	}
	if got := v.Tick(now.Add(down - time.Millisecond)); len(got) != 0 || v.State() != Backup {
		t.Fatalf("premature takeover: state=%s actions=%v", v.State(), got)
	}
	if actions := v.Tick(now.Add(down)); v.State() != Master {
		t.Fatalf("state after timeout = %s, actions=%v", v.State(), actions)
	}
}

func TestPreemptiveBackupTakesOverImmediately(t *testing.T) {
	now := time.Unix(1000, 0)
	cfg := testConfig(5, 200, 100*time.Millisecond, "10.0.0.2")
	cfg.PreemptMode = true
	v, _ := newStartedInstance(t, cfg, now)

	ad := testAdvertisement(t, 5, 100, 100*time.Millisecond, "10.0.0.3")
	actions, err := v.HandlePacket(ad, net.ParseIP("10.0.0.3"), now)
	if err != nil {
		t.Fatal(err)
	}
	if v.State() != Master {
		t.Fatalf("state = %s, want Master", v.State())
	}
	if !hasAction(actions, ActionTransitionToMaster) || !hasAction(actions, ActionSendAdvertisement) {
		t.Fatalf("preemption actions = %v", actions)
	}
	if got := sentPacket(t, actions).Priority; got != 200 {
		t.Fatalf("new master priority = %d, want 200", got)
	}
}

func TestPriorityZeroGracefulTakeoverUsesSkewTime(t *testing.T) {
	now := time.Unix(1000, 0)
	cfg := testConfig(11, 150, 200*time.Millisecond, "10.0.0.2")
	cfg.PreemptMode = false
	backup, _ := newStartedInstance(t, cfg, now)

	fullDown := backup.MasterDownInterval()
	if fullDown <= 0 {
		t.Fatalf("invalid Master_Down_Interval: %s", fullDown)
	}

	ad := testAdvertisement(t, 11, PriorityRelease, 200*time.Millisecond, "10.0.0.3")
	actions, err := backup.HandlePacket(ad, net.ParseIP("10.0.0.3"), now)
	if err != nil {
		t.Fatal(err)
	}
	if len(actions) != 0 || backup.State() != Backup {
		t.Fatalf("priority-zero handling: state=%s actions=%v", backup.State(), actions)
	}

	skew := backup.SkewTime()
	if got, want := backup.MasterDownTimer(), skew; got != want {
		t.Fatalf("Master_Down_Timer = %s, want Skew_Time %s", got, want)
	}
	if skew >= fullDown {
		t.Fatalf("Skew_Time %s is not shorter than full down interval %s", skew, fullDown)
	}
	if got, want := skew, 80*time.Millisecond; got != want {
		t.Fatalf("Skew_Time = %s, want %s", got, want)
	}
	deadline, ok := backup.MasterDownDeadline()
	if !ok || !deadline.Equal(now.Add(skew)) {
		t.Fatalf("graceful deadline = %s, %v, want %s", deadline, ok, now.Add(skew))
	}
	if got := backup.Tick(now.Add(skew - time.Millisecond)); len(got) != 0 {
		t.Fatalf("actions before skew elapsed: %v", got)
	}
	if actions := backup.Tick(now.Add(skew)); backup.State() != Master {
		t.Fatalf("state after skew = %s, actions=%v", backup.State(), actions)
	}
}

func TestMasterShutdownSendsPriorityZero(t *testing.T) {
	now := time.Unix(1000, 0)
	cfg := testConfig(13, 200, 100*time.Millisecond, "10.0.0.2")
	v, _ := newStartedInstance(t, cfg, now)
	if v.State() != Backup {
		t.Fatal("test setup did not start in Backup")
	}
	if actions := v.Tick(now.Add(v.MasterDownInterval())); v.State() != Master {
		t.Fatalf("state = %s, actions=%v", v.State(), actions)
	}

	actions := v.Shutdown(now.Add(2 * time.Second))
	if !hasAction(actions, ActionSendAdvertisement) {
		t.Fatalf("Shutdown actions = %v", actions)
	}
	if got := sentPacket(t, actions).Priority; got != PriorityRelease {
		t.Fatalf("retirement priority = %d, want 0", got)
	}
	if !hasAction(actions, ActionTransitionToInitialize) || v.State() != Initialize {
		t.Fatalf("shutdown state = %s, actions=%v", v.State(), actions)
	}
}

func TestDualMasterTieBreakByPrimaryIP(t *testing.T) {
	now := time.Unix(1000, 0)
	cfgA := testConfig(21, 100, 100*time.Millisecond, "10.0.0.2")
	cfgB := testConfig(21, 100, 100*time.Millisecond, "10.0.0.1")
	a, _ := newStartedInstance(t, cfgA, now)
	b, _ := newStartedInstance(t, cfgB, now)

	// Simulate a simultaneous timeout: both Backups enter Master before
	// hearing each other.
	if actions := a.Tick(now.Add(a.MasterDownInterval())); a.State() != Master {
		t.Fatalf("A state = %s, actions=%v", a.State(), actions)
	}
	if actions := b.Tick(now.Add(b.MasterDownInterval())); b.State() != Master {
		t.Fatalf("B state = %s, actions=%v", b.State(), actions)
	}
	adA := testAdvertisement(t, 21, 100, 100*time.Millisecond, "10.0.0.2")
	adB := testAdvertisement(t, 21, 100, 100*time.Millisecond, "10.0.0.1")

	if actions, err := a.HandlePacket(adB, net.ParseIP("10.0.0.1"), now); err != nil || len(actions) != 0 {
		t.Fatalf("higher-primary master A reacted to lower peer: actions=%v err=%v", actions, err)
	}
	actions, err := b.HandlePacket(adA, net.ParseIP("10.0.0.2"), now)
	if err != nil {
		t.Fatal(err)
	}
	if b.State() != Backup || !hasAction(actions, ActionTransitionToBackup) {
		t.Fatalf("lower-primary master B state=%s actions=%v", b.State(), actions)
	}
	if a.State() != Master || b.State() == Master {
		t.Fatalf("dual masters remain: A=%s B=%s", a.State(), b.State())
	}
}

func TestEqualPriorityBackupDoesNotPreemptOnIPAlone(t *testing.T) {
	now := time.Unix(1000, 0)
	cfg := testConfig(22, 100, 100*time.Millisecond, "10.0.0.2")
	v, _ := newStartedInstance(t, cfg, now)
	ad := testAdvertisement(t, 22, 100, 100*time.Millisecond, "10.0.0.1")
	actions, err := v.HandlePacket(ad, net.ParseIP("10.0.0.1"), now)
	if err != nil {
		t.Fatal(err)
	}
	if v.State() != Backup || len(actions) != 0 {
		t.Fatalf("equal-priority backup preempted: state=%s actions=%v", v.State(), actions)
	}
}

func TestOwnerIgnoresLowerPriorityMasterAdvertisements(t *testing.T) {
	now := time.Unix(1000, 0)
	cfg := testConfig(31, PriorityOwner, 100*time.Millisecond, "10.0.0.2")
	cfg.PreemptMode = false
	owner, _ := newStartedInstance(t, cfg, now)
	if owner.State() != Master {
		t.Fatal("owner did not start as Master")
	}
	ad := testAdvertisement(t, 31, 254, 100*time.Millisecond, "10.0.0.3")
	actions, err := owner.HandlePacket(ad, net.ParseIP("10.0.0.3"), now)
	if err != nil {
		t.Fatal(err)
	}
	if owner.State() != Master || len(actions) != 0 {
		t.Fatalf("owner yielded: state=%s actions=%v", owner.State(), actions)
	}
}

func TestAcceptModeIsIndependentOfElection(t *testing.T) {
	now := time.Unix(1000, 0)
	cfg := testConfig(41, 100, 100*time.Millisecond, "10.0.0.2")
	cfg.PreemptMode = false
	cfg.AcceptMode = false
	v, _ := newStartedInstance(t, cfg, now)
	if v.AcceptsVirtualAddresses() {
		t.Fatal("Backup should not accept virtual addresses")
	}
	if actions := v.Tick(now.Add(v.MasterDownInterval())); v.State() != Master {
		t.Fatalf("state=%s actions=%v", v.State(), actions)
	}
	if v.AcceptsVirtualAddresses() {
		t.Fatal("non-owner Master with Accept_Mode=false must not accept virtual addresses")
	}
	cfg.AcceptMode = true
	v2, _ := newStartedInstance(t, cfg, now)
	v2.state = Master
	if !v2.AcceptsVirtualAddresses() {
		t.Fatal("non-owner Master with Accept_Mode=true should accept virtual addresses")
	}
	if v2.IsAddressOwner() {
		t.Fatal("Accept_Mode must not imply address ownership")
	}
}

func TestWrongVRIDDoesNotMutateTimers(t *testing.T) {
	now := time.Unix(1000, 0)
	cfg := testConfig(51, 100, 100*time.Millisecond, "10.0.0.2")
	v, _ := newStartedInstance(t, cfg, now)
	before, _ := v.MasterDownDeadline()

	ad := testAdvertisement(t, 52, 200, 100*time.Millisecond, "10.0.0.3")
	if _, err := v.HandlePacket(ad, net.ParseIP("10.0.0.3"), now); !errors.Is(err, ErrVRIDMismatch) {
		t.Fatalf("wrong VRID error = %v", err)
	}
	after, _ := v.MasterDownDeadline()
	if v.State() != Backup || !after.Equal(before) {
		t.Fatalf("wrong VRID mutated state/deadline: state=%s before=%s after=%s", v.State(), before, after)
	}
}

func TestIPv6InstanceState(t *testing.T) {
	now := time.Unix(1000, 0)
	cfg := Config{
		VRID:                  61,
		Priority:              100,
		AdvertisementInterval: 100 * time.Millisecond,
		PreemptMode:           true,
		VirtualIPs:            []net.IP{net.ParseIP("2001:db8::10")},
		PrimaryIP:             net.ParseIP("fe80::2"),
	}
	v, _ := newStartedInstance(t, cfg, now)
	if v.IPVersion() != IPv6 {
		t.Fatalf("family = %s", v.IPVersion())
	}

	raw, err := testAdvertisement(t, 61, 100, 100*time.Millisecond, "fe80::3").MarshalIPv6(
		net.ParseIP("fe80::3"),
		net.ParseIP("ff02::1"),
	)
	if err != nil {
		t.Fatal(err)
	}
	actions, err := v.HandleRawAdvertisement(raw, IPv6, net.ParseIP("fe80::3"), net.ParseIP("ff02::1"), now)
	if err != nil {
		t.Fatalf("HandleRawAdvertisement: %v", err)
	}
	if v.State() != Backup || len(actions) != 0 {
		t.Fatalf("state=%s actions=%v", v.State(), actions)
	}
}
