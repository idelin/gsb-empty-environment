# Cross-language vector harness

The test suite verifies the TypeScript engine against golden vectors produced
by independent reference implementations of the same specifications:

- `murmur_ref.c` — canonical `MurmurHash3_x86_32` C implementation
  (aappleby/MurmurHash3 reference algorithm). Prints anchor hashes for UTF-8
  strings, every tail length 0–20 of `a`, multibyte input and non-zero seed.
- `murmur_fuzz.c` — stdin/stdout framed C oracle used by the 3,004-case
  randomized differential fuzz check (C hash vs compiled TypeScript).
- `gen_vectors.go` — independent Go translation of MurmurHash3 plus the
  fractional slice oracle (exact fixed-point `ratio` mode and classic
  `hash % 100` mode). Emits `test/vectors/reference-vectors.json`
  (48 hash vectors, 105 fractional cases).
- `render_ts_vectors.py` — renders the JSON table into the typed fixture
  `test/vectors/reference-vectors.ts` consumed by the Node test suite.

Regenerate the fixtures:

```bash
bash scripts/reference/generate-vectors.sh
npm test
```

The famous published anchors are also asserted directly in
`test/murmur3.test.ts`:

- `murmur3('') === 0x00000000` (seed 0)
- `murmur3('foo') === 0xf6a5c420`, i.e. signed `-156908512`, matching
  Python `mmh3.hash('foo')`
- `murmur3('hello') === 0x248bfa47`
- seed `0x9747b28c`: `murmur3('hello') === 0x5d7f56e8`,
  `murmur3('') === 0xebb6c228`

SemVer precedence was additionally cross-checked against the system
canonical `semver@7.6.1` (`semver.compare`) over 238,144 version pairs with
zero mismatches, and range satisfaction over 33,264 version/range/operator
combinations for all stable versions.
