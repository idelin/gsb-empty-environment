# Incremental Constraint State Machine

Zero-third-party-runtime-dependency TypeScript state machine for bounded structured-output generation. It consumes byte arrays one byte at a time, checks a restricted Schema as the JSON prefix grows, and fails on the exact byte that makes the prefix impossible.

The package is written in TypeScript and runs directly on Node.js 23 with `node --experimental-strip-types`; no runtime npm package is required.

## Quick Start

```ts
import { createIncrementalValidator } from './src/index.ts';

const schema = {
  type: 'object',
  properties: {
    name: { type: 'string', minLength: 1, maxLength: 32 },
    score: { type: 'number', minimum: 0, maximum: 100 },
    tags: { type: 'array', items: { type: 'string', enum: ['a', 'b'] }, maxItems: 4 },
    mode: { oneOf: [{ const: 'fast' }, { const: 'safe' }] },
  },
  required: ['name', 'score', 'tags', 'mode'],
  additionalProperties: false,
};

const machine = createIncrementalValidator(schema);
const checkpoint = machine.checkpoint();

for (const chunk of streamChunks) {
  const result = machine.push(chunk, {
    onDecision: (decision) => {
      if (!decision.accepted) {
        console.error(decision.violation);
      }
    },
  });

  if (!result.accepted) {
    machine.rollback(checkpoint);
    // Retry a speculative candidate from the saved byte boundary.
  }
}

const finalResult = machine.finish();
if (!finalResult.valid) throw finalResult.error;
```

For byte-by-byte use:

```ts
const decision = machine.feedByte(byte);
// decision.offset is the zero-based byte offset; decision.violation contains
// code, message, path, pointer, expected, actual and rejected branches.
```

## Supported Schema Constraints

- Objects: `properties`, `required`, `additionalProperties: false | schema`, `allowedProperties`, `forbiddenProperties`.
- Arrays: `items` schema or tuple array, `prefixItems`, `additionalItems`, `minItems`, `maxItems`.
- Strings: `minLength`, `maxLength`, string `enum`, and `const`.
- Numbers: `type: 'number' | 'integer'`, `minimum`, `maximum`, `exclusiveMinimum`, `exclusiveMaximum`, `multipleOf`, numeric `enum`, and `const`.
- Unions: `oneOf` with immediate branch elimination and final exclusivity checking, plus `anyOf` compatibility filtering.
- JSON lexical parsing is byte-oriented and preserves UTF-8 split across chunks; string key/value offsets are byte offsets.

## Early Failure Positions

- A forbidden or extra object key fails on the closing `"` byte of that key.
- An array over `maxItems` or a fixed tuple range fails on the first byte that starts the out-of-range element.
- A union with no surviving branch fails on the byte that removes the last candidate; `rejectedBranches` contains each branch reason.
- A numeric digit prefix that cannot be completed into the interval fails when the fatal digit arrives. The projection considers stopping now or appending arbitrary digits to the current integer prefix.
- Missing required keys and `minItems` are reported at the object/array closing bracket because another member could still be added before that byte.

Each violation includes:

```ts
interface ConstraintViolation {
  code: string;
  message: string;
  offset: number;       // zero-based offending byte
  position: number;     // offset + 1
  byte: number | null;  // offending byte value
  path: string;         // readable path, e.g. user.tags[0]
  pointer: string;      // RFC 6901 pointer
  segments: (string | number)[];
  rule?: string;
  expected?: unknown;
  actual?: unknown;
  rejectedBranches?: RejectedBranch[];
}
```

## Chunk And Checkpoint Guarantees

The machine has no chunk-boundary buffer or history scan. Every `push` delegates to the same deterministic `feedByte` transition used by byte-by-byte feeding. Therefore byte-by-byte, fixed-size, random-cut, and whole-buffer feeds produce the same per-byte acceptance/rejection stream.

`checkpoint()` clones the compact machine state at the current byte boundary. `restore(checkpoint)` / `rollback(checkpoint)` replaces the active state in constant-state-size time and does not replay input history. Checkpoints remain reusable after repeated rollbacks.

The active state stores parser frames, candidate branch progress, and the current lexical token; it does not retain the complete input stream. The regression suite includes a 32-level nested `oneOf` schema and asserts `getStateMemoryBytes() < 256 * 1024`.

## API

- `new IncrementalConstraintStateMachine(schema, options?)`
- `feedByte(byte): ByteDecision`
- `push(chunk, options?): PushResult` — aliases: `write`, `append`, `feedChunk`
- `checkpoint(): Checkpoint` — aliases: `saveCheckpoint`, `snapshot`, `createCheckpoint`
- `restore(checkpoint): RestoreResult` — aliases: `rollback`, `loadCheckpoint`, `restoreCheckpoint`, `rollbackTo`
- `finish(): ValidationResult`
- `getState(): MachineState`, `getStateMemoryBytes(): number`
- `IncrementalConstraintStateMachine.validate(schema, bytes, options?)`
- `createIncrementalValidator(schema, options?)`
- `validateBytes(schema, bytes, options?)`

Compatibility entry points: `src/index.ts`, `src/machine.ts`, `src/state-machine.ts`, `src/validator.ts`, and the root `index.ts`.

## Testing

```sh
npm test
```

The Node built-in test suite covers exact offsets/codes, multibyte UTF-8 splits, deterministic random chunk comparisons, checkpoint restoration across chunkings, repeated rollback, and the 32-level union memory bound.
