import { test, describe } from 'node:test';
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { fileURLToPath } from 'node:url';
import { dirname, join } from 'node:path';
import {
  IncrementalConstraintStateMachine,
  ViolationCode,
  validateBytes,
  STATE_POOL_LIMIT_BYTES,
  type ByteDecision,
  type SchemaDefinition,
} from '../src/index.ts';

const encoder = new TextEncoder();
const bytes = (text: string): Uint8Array => encoder.encode(text);
const here = dirname(fileURLToPath(import.meta.url));

interface DecisionSummary {
  offset: number;
  accepted: boolean;
  code: string | null;
  errorOffset: number | null;
  path: string;
}

function summarize(decision: ByteDecision): DecisionSummary {
  return {
    offset: decision.offset,
    accepted: decision.accepted,
    code: decision.violation?.code ?? null,
    errorOffset: decision.violation?.offset ?? null,
    path: decision.violation?.path ?? decision.path,
  };
}

function bytewiseDecisions(schema: SchemaDefinition, text: string): ByteDecision[] {
  const machine = new IncrementalConstraintStateMachine(schema);
  const input = bytes(text);
  const decisions: ByteDecision[] = [];
  for (const byte of input) decisions.push(machine.feedByte(byte));
  return decisions;
}

function chunksBySizes(input: Uint8Array, sizes: readonly number[]): Uint8Array[] {
  const chunks: Uint8Array[] = [];
  let position = 0;
  let sizeIndex = 0;
  while (position < input.length) {
    const size = sizes[sizeIndex % sizes.length];
    sizeIndex += 1;
    chunks.push(input.subarray(position, Math.min(input.length, position + size)));
    position += size;
  }
  return chunks;
}

function randomChunks(input: Uint8Array, seed: number, maxSize = 8): Uint8Array[] {
  let state = seed >>> 0;
  const random = () => {
    state = (state * 1664525 + 1013904223) >>> 0;
    return state / 0x100000000;
  };
  const chunks: Uint8Array[] = [];
  let position = 0;
  while (position < input.length) {
    const size = 1 + Math.floor(random() * maxSize);
    chunks.push(input.subarray(position, Math.min(input.length, position + size)));
    position += size;
  }
  return chunks;
}

function decisionsForChunks(
  schema: SchemaDefinition,
  chunks: readonly Uint8Array[],
): ByteDecision[] {
  const machine = new IncrementalConstraintStateMachine(schema);
  const decisions: ByteDecision[] = [];
  for (const chunk of chunks) {
    machine.push(chunk, {
      stopOnError: false,
      onDecision: (decision) => decisions.push(decision),
    });
  }
  return decisions;
}

function assertSameDecisionStream(actual: readonly ByteDecision[], expected: readonly ByteDecision[]) {
  assert.equal(actual.length, expected.length);
  assert.deepEqual(actual.map(summarize), expected.map(summarize));
}

describe('immediate byte-level violations', () => {
  test('rejects a forbidden property at the closing quote byte', () => {
    const schema: SchemaDefinition = {
      type: 'object',
      properties: { name: { type: 'string' } },
      required: ['name'],
      additionalProperties: false,
    };
    const text = '{"name":"ok","bad":1}';
    const input = bytes(text);
    const keyToken = '"bad"';
    const keyStart = text.indexOf(keyToken);
    const closingQuote = keyStart + keyToken.length - 1;

    const decisions = bytewiseDecisions(schema, text);
    const firstRejection = decisions.find((decision) => !decision.accepted);
    assert.ok(firstRejection?.violation);
    assert.equal(firstRejection.offset, closingQuote);
    assert.equal(firstRejection.violation.offset, closingQuote);
    assert.equal(firstRejection.violation.byte, 0x22);
    assert.equal(firstRejection.violation.code, ViolationCode.AdditionalPropertyNotAllowed);
    assert.equal(firstRejection.violation.path, 'bad');
    assert.equal(firstRejection.violation.pointer, '/bad');
    assert.equal(input[closingQuote], 0x22);
  });

  test('supports explicit forbiddenProperties with exact location', () => {
    const schema: SchemaDefinition = {
      type: 'object',
      properties: { ok: { type: 'number' } },
      forbiddenProperties: ['secret'],
    };
    const text = '{"ok":1,"secret":true}';
    const closeOffset = text.indexOf('"secret"') + 7;
    const machine = new IncrementalConstraintStateMachine(schema);
    let failure: ByteDecision | null = null;
    for (const byte of bytes(text)) {
      const decision = machine.feedByte(byte);
      if (!decision.accepted && !failure) failure = decision;
    }
    assert.equal(failure?.violation?.code, ViolationCode.ForbiddenProperty);
    assert.equal(failure?.offset, closeOffset);
    assert.equal(failure?.violation?.actual, 'secret');
  });

  test('reports missing required property at object closing brace', () => {
    const schema: SchemaDefinition = {
      type: 'object',
      properties: { a: { type: 'number' }, b: { type: 'number' } },
      required: ['a', 'b'],
      additionalProperties: false,
    };
    const text = '{"a":1}';
    const result = validateBytes(schema, bytes(text));
    assert.equal(result.valid, false);
    assert.equal(result.error?.code, ViolationCode.RequiredPropertyMissing);
    assert.equal(result.error?.offset, text.length - 1);
    assert.deepEqual(result.error?.segments, ['b']);
  });

  test('rejects the second array element at its first byte when maxItems is one', () => {
    const schema: SchemaDefinition = {
      type: 'array',
      items: { type: 'number' },
      maxItems: 1,
    };
    const text = '[1,2]';
    const decisions = bytewiseDecisions(schema, text);
    const rejection = decisions.find((decision) => !decision.accepted);
    assert.equal(rejection?.offset, 3);
    assert.equal(rejection.violation?.code, ViolationCode.ArrayMaxItems);
    assert.equal(rejection.violation.byte, 0x32);
    assert.deepEqual(rejection.violation.segments, [1]);
    assert.equal(rejection.violation.expected.maxItems, 1);
    assert.equal(rejection.violation.actual, 2);
  });

  test('reports minItems at array closing bracket', () => {
    const schema: SchemaDefinition = {
      type: 'array',
      items: { type: 'number' },
      minItems: 2,
    };
    const result = validateBytes(schema, bytes('[1]'));
    assert.equal(result.error?.code, ViolationCode.ArrayMinItems);
    assert.equal(result.error?.offset, 2);
    assert.equal(result.error?.actual, 1);
  });

  test('filters string enum prefixes at the first impossible character', () => {
    const schema: SchemaDefinition = { type: 'string', enum: ['red', 'blue'] };
    const text = '"redx"';
    const decisions = bytewiseDecisions(schema, text);
    const rejection = decisions.find((decision) => !decision.accepted);
    assert.equal(rejection?.offset, 4);
    assert.equal(rejection.violation?.code, ViolationCode.EnumMismatch);
    assert.equal(rejection.violation.actual, 'redx');
  });

  test('blocks a numeric prefix once digit completion cannot fit maximum', () => {
    const schema: SchemaDefinition = {
      type: 'object',
      properties: { count: { type: 'number', minimum: 0, maximum: 10 } },
      required: ['count'],
      additionalProperties: false,
    };
    const text = '{"count":11}';
    const decisions = bytewiseDecisions(schema, text);
    const rejection = decisions.find((decision) => !decision.accepted);
    assert.equal(rejection?.offset, text.indexOf('11') + 1);
    assert.equal(rejection.violation?.code, ViolationCode.NumberMaximum);
    assert.equal(rejection.violation.rule, 'numeric-prefix-maximum');
    assert.equal(rejection.violation.path, 'count');
  });

  test('accepts boundary numeric prefixes that can still terminate validly', () => {
    const schema = { type: 'number', minimum: 0, maximum: 10 };
    for (const text of ['0', '1', '10']) {
      const result = validateBytes(schema, bytes(text));
      assert.equal(result.valid, true, `${text} should be valid: ${result.error?.message}`);
    }
    const result = validateBytes(schema, bytes('11'));
    assert.equal(result.valid, false);
    assert.equal(result.error?.offset, 1);
  });

  test('blocks decimal and exponent prefixes at the crossing digit', () => {
    const decimal = bytewiseDecisions({ type: 'number', maximum: 1 }, '1.5');
    const decimalRejection = decimal.find((decision) => !decision.accepted);
    assert.equal(decimalRejection?.offset, 2);
    assert.equal(decimalRejection.violation?.code, ViolationCode.NumberMaximum);

    const exponent = bytewiseDecisions({ type: 'number', maximum: 100 }, '1e3');
    const exponentRejection = exponent.find((decision) => !decision.accepted);
    assert.equal(exponentRejection?.offset, 2);
    assert.equal(exponentRejection.violation?.code, ViolationCode.NumberMaximum);

    assert.equal(validateBytes({ type: 'number', maximum: 1 }, bytes('1.0')).valid, true);
    assert.equal(validateBytes({ type: 'number', maximum: 100 }, bytes('1e2')).valid, true);
  });

  test('eliminates every oneOf branch at forbidden key closure', () => {
    const schema: SchemaDefinition = {
      oneOf: [
        {
          type: 'object',
          properties: { a: { type: 'number' } },
          required: ['a'],
          additionalProperties: false,
        },
        {
          type: 'object',
          properties: { b: { type: 'number' } },
          required: ['b'],
          additionalProperties: false,
        },
      ],
    };
    const text = '{"c":1}';
    const closeQuote = text.indexOf('"c"') + 2;
    const decisions = bytewiseDecisions(schema, text);
    const rejection = decisions.find((decision) => !decision.accepted);
    assert.equal(rejection?.offset, closeQuote);
    assert.equal(rejection.violation?.code, ViolationCode.UnionBranchesExhausted);
    assert.equal(rejection.violation.rejectedBranches?.length, 2);
    assert.ok(rejection.violation.rejectedBranches?.every((branch) => branch.code));
  });

  test('filters compatible oneOf branches and accepts the unique discriminator branch', () => {
    const schema: SchemaDefinition = {
      oneOf: [
        {
          type: 'object',
          properties: {
            kind: { const: 'a' },
            value: { type: 'number', maximum: 10 },
          },
          required: ['kind', 'value'],
          additionalProperties: false,
        },
        {
          type: 'object',
          properties: {
            kind: { const: 'b' },
            value: { type: 'string', enum: ['ok'] },
          },
          required: ['kind', 'value'],
          additionalProperties: false,
        },
      ],
    };

    const validA = validateBytes(schema, bytes('{"kind":"a","value":1}'));
    assert.equal(validA.valid, true, validA.error?.message);
    const validB = validateBytes(schema, bytes('{"kind":"b","value":"ok"}'));
    assert.equal(validB.valid, true, validB.error?.message);

    const badDiscriminator = bytewiseDecisions(schema, '{"kind":"c","value":1}');
    const rejection = badDiscriminator.find((decision) => !decision.accepted);
    assert.equal(rejection?.violation?.code, ViolationCode.UnionBranchesExhausted);
    assert.equal(rejection?.violation.path, 'kind');
  });
});

describe('schema edge coverage', () => {
  test('empty schema acts as a wildcard for nested JSON values', () => {
    const result = validateBytes({}, bytes('{"a":[1,true,null,"x"],"b":{"c":{}}}'));
    assert.equal(result.valid, true, result.error?.message);
  });

  test('integer schema accepts digit starters and enforces integer range early', () => {
    const valid = validateBytes(
      { type: 'object', properties: { x: { type: 'integer', minimum: 1 } }, required: ['x'], additionalProperties: false },
      bytes('{"x":3}'),
    );
    assert.equal(valid.valid, true, valid.error?.message);

    const invalid = validateBytes(
      { type: 'object', properties: { x: { type: 'integer', maximum: 2 } }, required: ['x'], additionalProperties: false },
      bytes('{"x":3}'),
    );
    assert.equal(invalid.error?.code, ViolationCode.NumberMaximum);
    assert.equal(invalid.error.offset, 5);
  });

  test('anyOf filters incompatible starters without exclusivity failure', () => {
    assert.equal(validateBytes({ anyOf: [{ type: 'string' }, { type: 'number' }] }, bytes('42')).valid, true);
    assert.equal(validateBytes({ anyOf: [{ type: 'string' }, { type: 'number' }] }, bytes('"x"')).valid, true);
    const rejected = validateBytes({ anyOf: [{ type: 'string' }, { type: 'number' }] }, bytes('true'));
    assert.equal(rejected.error?.code, ViolationCode.UnionBranchesExhausted);
    assert.equal(rejected.error.offset, 0);
  });

  test('reports UTF-8 key closure using byte offsets', () => {
    const schema: SchemaDefinition = {
      type: 'object',
      properties: { '😀': { type: 'number' } },
      additionalProperties: false,
    };
    const text = '{"😀":1,"é":2}';
    const keyStart = text.indexOf('"é"');
    const closingByte = encoder.encode(text.slice(0, keyStart + 2)).length;
    const result = validateBytes(schema, bytes(text));
    assert.equal(result.error?.code, ViolationCode.AdditionalPropertyNotAllowed);
    assert.equal(result.error.offset, closingByte);
    assert.equal(result.error.byte, 0x22);
    assert.equal(result.error.path, 'é');
  });

  test('supports write/append aliases and numeric array input', () => {
    const machine = new IncrementalConstraintStateMachine({ type: 'number', minimum: 0 });
    const result = machine.write([49, 50]);
    assert.equal(result.accepted, true);
    assert.equal(machine.finish().valid, true);
  });
});

describe('chunking equivalence', () => {
  const schema: SchemaDefinition = {
    type: 'object',
    properties: {
      name: { type: 'string', minLength: 1, maxLength: 12 },
      count: { type: 'number', minimum: 0, maximum: 20 },
      tags: { type: 'array', items: { type: 'string', enum: ['x', 'y'] }, maxItems: 3 },
      choice: { oneOf: [{ const: 'a' }, { const: 'b' }] },
    },
    required: ['name', 'count', 'tags', 'choice'],
    additionalProperties: false,
  };

  const corpus = [
    '{"name":"alpha","count":12,"tags":["x","y"],"choice":"a"}',
    '{"name":"beta","count":21,"tags":["x"],"choice":"b"}',
    '{"name":"tool","count":3,"tags":["z"],"choice":"a"}',
    '{"name":"emoji-😀","count":9,"tags":["y"],"choice":"b"}',
    '{"name":"broken",',
    '{"name":"x","count":1,"tags":["x","y","z"],"choice":"a"}',
  ];

  test('byte, fixed-size, random, and whole feeds produce identical decisions', () => {
    for (const [corpusIndex, text] of corpus.entries()) {
      const input = bytes(text);
      const expected = bytewiseDecisions(schema, text);
      const strategies: Array<[string, readonly Uint8Array[]]> = [
        ['whole', [input]],
        ['bytes', chunksBySizes(input, [1])],
        ['fixed-2', chunksBySizes(input, [2])],
        ['fixed-3', chunksBySizes(input, [3])],
        ['fixed-7', chunksBySizes(input, [7])],
        ['random-1', randomChunks(input, 100 + corpusIndex)],
        ['random-2', randomChunks(input, 900 + corpusIndex, 13)],
      ];
      for (const [name, chunks] of strategies) {
        const actual = decisionsForChunks(schema, chunks);
        assertSameDecisionStream(actual, expected);
      }
    }
  });

  test('splitting inside multibyte UTF-8 sequences is equivalent', () => {
    const text = '{"name":"😀-é","count":1,"tags":[],"choice":"a"}';
    const input = bytes(text);
    const expected = bytewiseDecisions(schema, text);
    for (let seed = 1; seed <= 20; seed += 1) {
      const chunks = randomChunks(input, seed * 7919, 4);
      assertSameDecisionStream(decisionsForChunks(schema, chunks), expected);
    }
  });
});

describe('checkpoints and rollback', () => {
  const schema: SchemaDefinition = {
    type: 'object',
    properties: {
      a: { type: 'number', minimum: 0, maximum: 10 },
      b: { type: 'string', enum: ['ok', 'good'] },
    },
    required: ['a', 'b'],
    additionalProperties: false,
  };
  const prefixText = '{"a":1,';
  const badSuffix = '"b":"bad"}';
  const goodSuffix = '"b":"ok"}';

  test('rolls back speculative failure without rescanning history', () => {
    const machine = new IncrementalConstraintStateMachine(schema);
    machine.push(bytes(prefixText));
    const checkpoint = machine.checkpoint();
    assert.equal(checkpoint.offset, prefixText.length - 1);

    machine.push(bytes(badSuffix));
    assert.equal(machine.status, 'rejected');
    assert.ok(machine.violation);

    const restored = machine.rollback(checkpoint);
    assert.equal(restored.offset, prefixText.length - 1);
    assert.equal(machine.status, 'running');
    assert.equal(machine.violation, null);

    const suffixDecisions: ByteDecision[] = [];
    machine.push(bytes(goodSuffix), {
      stopOnError: false,
      onDecision: (decision) => suffixDecisions.push(decision),
    });
    const result = machine.finish();
    assert.equal(result.valid, true, result.error?.message);
    assert.ok(suffixDecisions.every((decision) => decision.accepted));
  });

  test('same checkpoint restores identically under different suffix chunkings', () => {
    const checkpointMachine = new IncrementalConstraintStateMachine(schema);
    checkpointMachine.push(bytes(prefixText));
    const checkpoint = checkpointMachine.checkpoint();

    const reference = new IncrementalConstraintStateMachine(schema);
    reference.push(bytes(prefixText));
    const expectedSuffix: ByteDecision[] = [];
    for (const byte of bytes(goodSuffix)) {
      expectedSuffix.push(reference.feedByte(byte));
    }
    assert.equal(reference.finish().valid, true);

    const suffixInput = bytes(goodSuffix);
    const strategies = [
      [suffixInput],
      chunksBySizes(suffixInput, [1]),
      chunksBySizes(suffixInput, [2]),
      chunksBySizes(suffixInput, [3]),
      chunksBySizes(suffixInput, [1, 2, 3]),
      randomChunks(suffixInput, 4242),
    ];

    for (const strategy of strategies) {
      const machine = new IncrementalConstraintStateMachine(schema);
      machine.restore(checkpoint);
      const actual: ByteDecision[] = [];
      for (const chunk of strategy) {
        machine.push(chunk, { stopOnError: false, onDecision: (d) => actual.push(d) });
      }
      assert.equal(machine.finish().valid, true);
      assert.deepEqual(actual.map(summarize), expectedSuffix.map(summarize));
    }
  });

  test('checkpoint snapshots remain reusable after repeated rollbacks', () => {
    const machine = new IncrementalConstraintStateMachine(schema);
    machine.push(bytes(prefixText));
    const checkpoint = machine.checkpoint();

    for (const suffix of [badSuffix, '"b":"good"}', badSuffix]) {
      machine.restore(checkpoint);
      const result = machine.push(bytes(suffix));
      if (suffix === badSuffix) {
        assert.equal(result.accepted, false);
        assert.equal(machine.status, 'rejected');
      } else {
        assert.equal(result.accepted, true);
        assert.equal(machine.finish().valid, true);
      }
    }

    machine.restore(checkpoint);
    machine.push(bytes(goodSuffix));
    assert.equal(machine.finish().valid, true);
  });
});

describe('depth and resource bounds', () => {
  test('supports 32 nested union levels with active state under 256 KiB', () => {
    let schema: SchemaDefinition = {
      type: 'object',
      properties: { leaf: { type: 'number', minimum: 0, maximum: 9 } },
      required: ['leaf'],
      additionalProperties: false,
    };

    for (let depth = 0; depth < 32; depth += 1) {
      const child = schema;
      schema = {
        oneOf: [
          {
            type: 'object',
            properties: { next: child },
            required: ['next'],
            additionalProperties: false,
          },
          {
            type: 'object',
            properties: { terminal: { const: 'stop' } },
            required: ['terminal'],
            additionalProperties: false,
          },
        ],
      };
    }

    let text = '{"leaf":7}';
    for (let depth = 0; depth < 32; depth += 1) {
      text = `{"next":${text}}`;
    }

    let peakStateBytes = 0;
    const machine = new IncrementalConstraintStateMachine(schema, {
      onDecision: () => {
        peakStateBytes = Math.max(peakStateBytes, machine.getStateMemoryBytes());
      },
    });
    const result = machine.push(bytes(text));
    assert.equal(result.accepted, true, machine.violation?.message);
    assert.equal(machine.finish().valid, true);

    const stateBytes = machine.getStateMemoryBytes();
    assert.ok(
      stateBytes < STATE_POOL_LIMIT_BYTES,
      `active state pool was ${stateBytes} bytes, expected < ${STATE_POOL_LIMIT_BYTES}`,
    );
    assert.ok(
      peakStateBytes < STATE_POOL_LIMIT_BYTES,
      `peak active state pool was ${peakStateBytes} bytes, expected < ${STATE_POOL_LIMIT_BYTES}`,
    );
  });
});

describe('package constraints', () => {
  test('has no third-party runtime dependencies', () => {
    const packagePath = join(here, '..', 'package.json');
    const manifest = JSON.parse(readFileSync(packagePath, 'utf8'));
    assert.equal(manifest.dependencies, undefined);
    assert.equal(manifest.devDependencies, undefined);
    assert.equal(manifest.type, 'module');
  });
});
