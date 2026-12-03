# JMAP Batch Executor and Cursor Diff Engine

Package `jmap` implements a standard-library-only Go runtime for the JMAP
batch/synchronization requirements in `README.md`.

Import path:

```go
import "prescreen.local/ps-4990a790b1/jmap"
```

## Batch execution and result references

`Executor.Execute` runs `Request.MethodCalls` in wire order. Method errors are
returned as JMAP `error` responses and later independent calls still run.

References support both the RFC 8620 `#argumentName` convention and ordinary
`ResultReference` object values:

```json
{
  "#ids": {
    "resultOf": "query-call",
    "name": "Email/query",
    "path": "/ids"
  }
}
```

`ExtractJSONPointer` supports RFC 6901 escaping and the extended `*` token:

- `/list/0/id` selects one nested value.
- `/list/*/id` maps every array element and flattens wildcard results.
- `/created/*/id` also enumerates object values for created-id maps.
- References to missing, future, duplicate-unavailable, failed, or
  name-mismatched calls fail with `invalidResultReference`.

The executor is also an `http.Handler` and accepts a JMAP JSON POST body.

## State and change windows

`Engine` maintains per-account monotonic numeric states and a rolling change
journal. `WithHistoryDepth(n)` limits retained account-wide events.

`Engine.Changes` implements the `Email/changes` response shape:

```go
response, err := engine.Changes(jmap.ChangesRequest{
    AccountID:  "account-1",
    Type:       "Email",
    SinceState: previousState,
    MaxChanges: 25,
})
```

A cursor older than the oldest resumable retained boundary returns
`ProtocolError` with type `cannotCalculateChanges`. Callers must issue a full
`Email/query` resynchronization instead of receiving a silent partial delta.
`MaxChanges` pages by event cursor; `hasMoreChanges` and `newState` identify
the next page.

## Query changes

`Engine.Query` evaluates JSON equality filters and stable multi-key sorting,
then stores the full ordered result under an opaque `queryState`.

`Engine.QueryChanges` requires the same filter/sort fingerprint and returns:

- `removed`: old ordered IDs absent from the current result.
- `added`: current new IDs with their zero-based current `index`.
- `total`, `hasMoreChanges`, and a continuation `newQueryState` when paged.

The returned patch can be applied to a client array with:

```go
nextIDs, err := jmap.ApplyQueryChanges(previousQuery.IDs, changes)
```

Additions are inserted in ascending index order, matching the final-result
indices carried by `QueryAdded`.

## Verification

```sh
go test -count=1 ./...
go test -race -count=1 ./jmap
go vet ./...
```

The focused tests cover a three-hop reference chain, failed/dangling references,
RFC `#ids` stripping and conflict handling, rolling-window truncation and
change paging, out-of-order insertion indices, removed/added patch application,
query pagination, and the HTTP adapter.
