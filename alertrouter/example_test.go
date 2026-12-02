package alertrouter_test

import (
	"fmt"
	"time"

	"prescreen.local/ps-247255127e/alertrouter"
)

func Example() {
	topo := alertrouter.NewTopology()
	if err := topo.AddDependency("sw-core", "host-7"); err != nil {
		panic(err)
	}
	if err := topo.AddDependency("host-7", "svc-billing"); err != nil {
		panic(err)
	}

	notifier := alertrouter.NotifierFunc(func(n alertrouter.Notification) {
		for _, alert := range n.Alerts {
			fmt.Printf("%s: %s on %s\n", n.Kind, alert.AlertName(), alert.ResourceID)
		}
	})

	now := time.Date(2026, 12, 3, 9, 0, 0, 0, time.UTC)
	engine, err := alertrouter.NewEngine(alertrouter.Config{
		Topology:  topo,
		Notifier:  notifier,
		GroupWait: alertrouter.NoGrouping,
		Now:       func() time.Time { return now },
	})
	if err != nil {
		panic(err)
	}

	// The service alert arrives first and is announced.
	svc := alertrouter.Alert{
		Fingerprint: "svc-1",
		ResourceID:  "svc-billing",
		Status:      alertrouter.StatusFiring,
		Labels:      map[string]string{"alertname": "ServiceDown"},
		StartsAt:    now,
	}
	if err := engine.ProcessAt(svc, now); err != nil {
		panic(err)
	}

	// The root switch fault arrives afterwards and inhibits the service.
	now = now.Add(time.Second)
	sw := alertrouter.Alert{
		Fingerprint: "sw-1",
		ResourceID:  "sw-core",
		Status:      alertrouter.StatusFiring,
		Labels:      map[string]string{"alertname": "SwitchDown"},
		StartsAt:    now,
	}
	if err := engine.ProcessAt(sw, now); err != nil {
		panic(err)
	}

	snap, _ := engine.Alert("svc-1")
	fmt.Printf("service suppressed=%q visible roots=%d\n",
		snap.Suppressed, len(engine.VisibleAlerts()))

	// When the switch recovers and the service is still down, the
	// back-fill notification fires immediately.
	now = now.Add(time.Second)
	sw.Status = alertrouter.StatusResolved
	sw.EndsAt = now
	if err := engine.ProcessAt(sw, now); err != nil {
		panic(err)
	}

	// Output:
	// firing: ServiceDown on svc-billing
	// firing: SwitchDown on sw-core
	// service suppressed="inhibited" visible roots=1
	// resolved: SwitchDown on sw-core
	// firing: ServiceDown on svc-billing
}
