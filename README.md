# JQ Stream Parser

Zero-dependency, TypeScript-first incremental parser for the jq filter
language. It consumes arbitrary `Uint8Array` slices, persists lexical state
across chunk boundaries, emits tokens and AST nodes, and reports precise
line/column/byte-offset diagnostics.

The primary engine is the synchronous fast kernel in
`src/jq-fast-parser.ts` driven by `src/jq-fast-stream.ts`. The main module
`src/jq-stream-parser.ts` contains the shared UTF-8/escape/context lexer and
a persistent generator-based reference engine (`GeneratorJqStreamParser`).

## Usage

```ts
import { parseJqChunks } from './src/index.ts';

const chunks: Uint8Array[] = [
  new TextEncoder().encode('{"a": .x, '),
  new TextEncoder().encode('($k): "v \\(1 + 2)"}; '),
  new TextEncoder().encode('reduce .[] as $i (0; . + $i)'),
];

const result = parseJqChunks(chunks);

console.log(result.programs);
console.log(result.diagnostics);
```

For a complete in-memory string or byte array:

```ts
import { parseJq } from './src/index.ts';

const result = parseJq('1 | "x \\(.)"');
```

For an event-driven host:

```ts
import { JqStreamParser } from './src/index.ts';

const parser = new JqStreamParser({
  onToken: (token) => console.log(token.type, token.value, token.start),
  onNode: (node) => console.log(node.type, node.start, node.end),
  onProgram: (program) => console.log('program', program),
  onDiagnostic: (diagnostic) => console.error(diagnostic),
});

for (const chunk of networkChunks) {
  const batch = parser.push(chunk);
  // batch.tokens / batch.nodes / batch.programs / batch.diagnostics
}

const tail = parser.finish();
```

`push()` also accepts `ArrayBuffer` and array-like byte sequences. `write()`
is a stream-compatible alias; `end(chunk?)` pushes an optional final chunk
and flushes.

## Positions

Every token, node and diagnostic span contains:

- `start.offset` / `end.offset`: zero-based UTF-8 byte offsets.
- `start.line` / `end.line`: one-based lines.
- `start.column` / `end.column`: one-based Unicode code-point columns.
- `start.byteColumn` / `end.byteColumn`: zero-based byte columns within the
  line.

Split multibyte UTF-8 sequences, split `\uXXXX` escapes and surrogate pairs,
split `\(` interpolation introducers, comments and operators all retain one
deterministic lexical state. Feeding one byte at a time, fixed-size chunks,
random chunks, or the whole input produces the same token/AST/diagnostic
result from `parseJq` / `parseJqChunks` (diagnostics are sorted by source
position in collected results).

## Supported surface

- Pipelines, commas, alternatives, `and`/`or`, comparisons and arithmetic.
- Assignment and compound assignment operators.
- Objects with bare keys, string keys, dynamic `($key)` keys and shorthand
  `{ key }`; arrays, indexes and slices.
- `.`, `.field`, postfix `?`, calls and semicolon-separated call arguments.
- Double-quoted strings with escapes, `\uXXXX`, surrogate pairs, nested
  `\(...)` interpolations and `@base64`/`@uri`/other `@format` prefixes.
- `if/then/elif/else/end`, `try/catch`, `def` parameters and continuations,
  `as $binding` and array/object binding patterns.
- `reduce` and `foreach` bindings/initial/update/extract clauses.
- `label`/`break`, `#` comments and semicolon-separated top-level programs.
- Error recovery synchronizes at depth-aware top-level semicolons and continues
  with later programs.

## Validation

```sh
npm test
npm run stress
```

The Node test suite includes chunking equivalence across byte-wise, fixed and
seeded random cuts, exact diagnostic locations, semicolon recovery, deep nested
interpolation and randomized arbitrary-byte fuzzing.

The module has no runtime dependencies. Running TypeScript directly requires
Node 23's type stripping (the npm test script passes
`--experimental-strip-types`).
