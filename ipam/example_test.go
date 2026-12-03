package ipam_test

import (
	"errors"
	"fmt"
	"time"

	"prescreen.local/ps-bce93b5016/ipam"
)

func Example() {
	clock := time.Unix(1_700_000_000, 0)
	cfg := ipam.Config{Ranges: []ipam.Range{{
		Subnet:       "10.0.0.0/29",
		Gateway:      "10.0.0.1",
		WindowPrefix: 30,
		Excludes:     []ipam.ExcludeRange{{CIDR: "10.0.0.4/32"}},
	}}}
	allocator, err := ipam.New(cfg, ipam.WithClock(func() time.Time { return clock }))
	if err != nil {
		panic(err)
	}

	lease, err := allocator.Allocate(ipam.AllocateOptions{
		ContainerID: "pod-123",
		IfName:      "eth0",
		Family:      ipam.FamilyIPv4,
		TTL:         time.Hour,
	})
	if err != nil {
		panic(err)
	}

	// Replaying the same CNI ADD returns the identical lease idempotently.
	replayed, err := allocator.Allocate(ipam.AllocateOptions{
		ContainerID: "pod-123",
		IfName:      "eth0",
		Family:      ipam.FamilyIPv4,
		TTL:         time.Hour,
	})
	if err != nil {
		panic(err)
	}

	// A different container cannot steal a held static address.
	_, err = allocator.Allocate(ipam.AllocateOptions{
		ContainerID: "intruder",
		IfName:      "eth0",
		RequestedIP: lease.FirstIP(),
	})

	clock = clock.Add(2 * time.Hour)
	cleaned := allocator.CleanExpired()

	fmt.Println("first:", lease.FirstIP().String())
	fmt.Println("replay equal:", replayed.FirstIP().String() == lease.FirstIP().String())
	fmt.Println("intruder rejected:", errors.Is(err, ipam.ErrIPInUse))
	fmt.Println("expired leases cleaned:", cleaned)
	// Output:
	// first: 10.0.0.2
	// replay equal: true
	// intruder rejected: true
	// expired leases cleaned: 1
}
