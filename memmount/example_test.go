package memmount_test

import (
	"fmt"

	"formal.local/w01-35f1bd1976/memmount"
)

// ExampleRecoveryWorkflow is an importable end-to-end reference for a host
// recovery verifier: build the in-memory view, declare a signed-boundary
// gap, decide recoverability through both engines, issue a credential and
// revoke it at (object, sub-range) granularity.
func Example() {
	world := memmount.NewWorld()
	_ = world.Apply(memmount.Op{
		Kind: memmount.OpMount,
		Path: "svc/data",
		Node: memmount.Node{
			Kind:        memmount.KindRegular,
			Object:      "obj-data",
			Range:       memmount.Range{Offset: 0, Len: 4096},
			Mask:        memmount.MaskRead,
			Propagation: memmount.PropPrivate,
		},
	})

	// A private node is its own propagation domain root.
	fmt.Println("domain:", world.DomainRoot("svc/data"))

	gap := memmount.Gap{
		AllowedOps: []memmount.OpKind{memmount.OpMount, memmount.OpRemove},
		Scope:      "svc",
		Entry: memmount.Checkpoint{Entries: []memmount.Attested{
			{Path: "svc/data", Node: node()},
		}},
		Exit: memmount.Checkpoint{Entries: []memmount.Attested{
			{Path: "svc/data", Node: node()},
		}},
	}
	var log memmount.Log
	log.AppendGap(gap)

	uni := memmount.BuildUniverse(world, log, "svc/data")
	eng := memmount.DefaultEngine()
	policy := memmount.Policy{MaxMask: memmount.MaskRead | memmount.MaskWrite}
	query := memmount.Query{Path: "svc/data"}

	abstract := eng.Analyze(world, log, query, policy)
	reference := eng.AnalyzeReference(world, log, uni, query, policy)
	fmt.Println("abstract:", abstract.Verdict)
	fmt.Println("reference:", reference.Verdict, "histories:", reference.Histories)

	store := memmount.NewCredentialStore()
	cred, err := store.Issue(abstract)
	if err != nil {
		fmt.Println("issue:", err)
		return
	}
	got, ok := store.Get(cred.ID)
	fmt.Println("stored:", ok, "live:", store.LiveCount(), "len:", store.Len())

	// Tighten policy and invalidate only the overlapping sub-range.
	revoked := store.RevokeRange("obj-data", memmount.Range{Offset: 4000, Len: 100})
	fmt.Println("range-revoked:", revoked)
	err = store.Validate(got.ID, got.Object, got.Range, got.Mask)
	fmt.Println("validate after range revoke:", err)

	// Object-level revocation leaves other objects untouched.
	fmt.Println("object-revoked:", store.RevokeObject("other-object"))

	// Output:
	// domain: svc/data
	// abstract: Recoverable
	// reference: Recoverable histories: 1
	// stored: true live: 1 len: 1
	// range-revoked: 1
	// validate after range revoke: memmount: credential has been revoked
	// object-revoked: 0
}

func node() memmount.Node {
	return memmount.Node{
		Kind:        memmount.KindRegular,
		Object:      "obj-data",
		Range:       memmount.Range{Offset: 0, Len: 4096},
		Mask:        memmount.MaskRead,
		Propagation: memmount.PropPrivate,
	}
}
