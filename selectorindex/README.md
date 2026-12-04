# selectorindex

`selectorindex` is a Go standard-library-only package for Kubernetes-style
label/field selectors and bidirectional inverted-index event routing.

## Quick start

```go
engine := selectorindex.NewEngine()

labelSelector, err := selectorindex.ParseLabelSelector(
    "app=web,tier in (frontend,backend),!deprecated",
)
if err != nil {
    panic(err)
}
fieldSelector, err := selectorindex.ParseFieldSelector(
    "status.phase=Running,spec.nodeName!=node-1",
)
if err != nil {
    panic(err)
}
selector := selectorindex.NewSelector(labelSelector, fieldSelector)

_, err = engine.UpsertObject(selectorindex.NewFlatObject(
    "pod-1",
    map[string]string{"app": "web", "tier": "frontend"},
    map[string]string{
        "status.phase":  "Running",
        "spec.nodeName": "node-2",
    },
))
if err != nil {
    panic(err)
}

ids := engine.QueryIDs(selector)

err = engine.Subscribe("watcher-1", selector, func(event selectorindex.Event) {
    // event.Type is ADDED, MODIFIED, or DELETED.
})
```

A channel-backed watcher is also available:

```go
watch, err := engine.Watch("watcher-2", selector, 64)
// consume <-watch.Events()
defer watch.Close()
```

## Semantics

- Label keys support an optional DNS subdomain prefix, `/`, and a name of at
  most 63 characters.
- Label values are empty or at most 63 valid label characters.
- `=`, `==`, and `!=` are equality requirements. `!=` requires the key to
  exist, matching Kubernetes label semantics.
- `key in (...)` requires a present value in the set.
- `key notin (...)` matches a missing key or a present value outside the set.
- Bare `key` requires existence; `!key` requires absence.
- Contradictory conjunctions such as `env=prod,env!=prod` or
  `tier in (a),tier notin (a)` are detected and always match nothing.
  `ParseLabelSelector` returns the parsed selector with
  `IsContradictory() == true`; `ParseLabelSelectorChecked` additionally
  returns `ErrContradictory`.
- Field paths are dot-separated and can be evaluated against dotted string
  maps, nested maps, pointers, or exported structs with JSON tags.

## Index layout

- Forward indexes map `label key/value` and `field path/value` to object IDs,
  plus key/path presence sets. Positive equality, `in`, and existence
  constraints are intersected before negative and field residual conditions
  are evaluated.
- Reverse indexes map every constrained label key/field path and chosen
  primary routing key to subscription IDs. A materialized
  `subscription -> objects` and `object -> subscriptions` relation classifies
  updates as `ADDED`, `MODIFIED`, or `DELETED`.
- `UpsertObject` snapshots and copies input maps, updates forward indexes,
  computes old/new matches for candidates, maintains match relations, and
  returns subscription-scoped events.
- `Unsubscribe` removes reverse postings and match relations; object deletion
  emits `DELETED` for prior matches.

## Tests

```sh
go test ./... -count=1
go test ./selectorindex -race -count=1
go test ./selectorindex -bench=. -run='^$'
```

The differential tests use an independent full-linear oracle over all
objects and subscriptions and cover empty selectors, negative combinations,
contradictions, random mutations, query consistency, and high-frequency Watch
routing.
