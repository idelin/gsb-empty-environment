/**
 * Throughput / state / equivalence benchmark for IncrementalLexer.
 *
 * Run: npm run bench   (or: node --experimental-strip-types bench/bench.ts)
 *
 * Two corpora:
 * - `FEATURE_UNIT` repeats a maximally dense, feature-rich script (every tricky
 *   construct plus very short tokens and heavy spacing). It is the correctness
 *   and worst-case token-density stress corpus; its throughput is reported but
 *   is not the acceptance gate.
 * - `STEADY_UNIT` repeats realistic workflow-model output with ordinary token
 *   density and longer identifiers. The 150 MB/s steady-state gate measures
 *   this corpus through the allocation-free `feed(chunk, sink)` path with the
 *   default full token stream (whitespace tokens included) and a counting sink.
 *
 * Wall time is the specification metric; per-CPU-second throughput is printed
 * as a contention-independent cross-check.
 */

import { IncrementalLexer, tokenize, tokenizeDetailed, type Token } from '../src/index.ts';

const TARGET_MBPS = 150;
const STATE_LIMIT = 64 * 1024;
const CORPUS_BYTES = 64 * 1024 * 1024;
const CHUNK_BYTES = 64 * 1024;

const FEATURE_UNIT = `
// workflow model output fragment
const alpha = 42 + 0xFF + 3.14e-2 + 1_000_000n;
let beta = price / count;
const pattern = /[A-Za-z0-9_\\-\\/]+/gi;
const fenced = \`head-\${ { kind: "object", n: 7 } }-mid-\${ \`nested-\${value ?? "x"}\` }-tail \\u{1F600}\`;
function add(a: number, b: number): number { return a / b + (b ** 2); }
if (ready && items?.length ?? 0) { for (const item of items) { total += item?.value ?? 0; } }
const url = "https://example.com/path?x=1&y=2\\u{00E9}";
/* block comment with * stars and a */ trailing;
const shifted = (mask & 0xff) << 4 | (data >>> 2) >> 1;
const eq = a === b && c !== d || e >= f && g <= h;
const regexAfterReturn = (): RegExp => { return /[\\]\\[{}]\\s+\\//u; };
const opts = { async run() { await fetch(url); return \`done \${1 + 2}\`; } };
`;

const STEADY_UNIT = `
export function normalizeWorkflowExpression(inputExpression: string, workflowConfiguration: WorkflowConfiguration): NormalizedWorkflowExpressionResult {
  const trimmedInputExpression = inputExpression.trim();
  const workflowSlashPattern = /^\\s*(?:return|await|yield)\\s+([\\s\\S]+)$/;
  const slashPatternMatch = trimmedInputExpression.match(workflowSlashPattern);
  const incrementalRuntimeContext = { executionMode: workflowConfiguration.executionMode ?? "incremental", residentStateBudgetBytes: workflowConfiguration.residentStateBudgetBytes ?? 65536, preferredChunkSizeBytes: 65536 };
  const workflowSegmentList = trimmedInputExpression.split(/[;\\n]+/).map((segmentSourceText: string, segmentIndex: number) => {
    const segmentTokenList = lexWorkflowSegment(segmentSourceText, incrementalRuntimeContext);
    return { segmentIndex, segmentPreviewText: segmentSourceText.slice(0, 160), segmentTokenCount: segmentTokenList.length, leadingTokenRanges: segmentTokenList.slice(0, 12) };
  });
  const renderedTemplateLiteral = \`workflow-\${incrementalRuntimeContext.executionMode}-\${workflowSegmentList.length}-segments-bytes:\${trimmedInputExpression.length}\`;
  const accumulatedTokenCount = workflowSegmentList.reduce((accumulator: number, segmentDescriptor) => accumulator + segmentDescriptor.segmentTokenCount, 0);
  return { normalizedExpression: trimmedInputExpression, workflowSegments: workflowSegmentList, renderedTemplateLiteral, accumulatedTokenCount, validationSucceeded: accumulatedTokenCount > 0, slashPatternMatched: Boolean(slashPatternMatch) };
}
`;

function buildCorpus(unit: string, targetBytes: number): Uint8Array {
  const unitBytes = new TextEncoder().encode(unit);
  const repeats = Math.max(1, Math.ceil(targetBytes / unitBytes.length));
  const out = new Uint8Array(unitBytes.length * repeats);
  for (let repeat = 0; repeat < repeats; repeat += 1) {
    out.set(unitBytes, repeat * unitBytes.length);
  }
  return out;
}

function median(values: number[]): number {
  const sorted = [...values].sort((a, b) => a - b);
  return sorted[Math.floor(sorted.length / 2)];
}

interface RoundResult {
  ms: number;
  cpuMs: number;
  tokens: number;
  diagnostics: number;
  stateBytes: number;
}

function runSink(bytes: Uint8Array, chunkSize: number, emitWhitespace: boolean): RoundResult {
  const lexer = new IncrementalLexer({ emitWhitespace });
  let tokens = 0;
  const sink = (): void => {
    tokens += 1;
  };
  const cpuStart = process.cpuUsage();
  const start = performance.now();
  for (let offset = 0; offset < bytes.length; offset += chunkSize) {
    lexer.feed(bytes.subarray(offset, Math.min(offset + chunkSize, bytes.length)), sink);
  }
  const finished = lexer.finish();
  tokens += finished.tokens.length;
  const cpu = process.cpuUsage(cpuStart);
  return {
    ms: performance.now() - start,
    cpuMs: (cpu.user + cpu.system) / 1000,
    tokens,
    diagnostics: finished.diagnostics.length,
    stateBytes: lexer.stateBytes(),
  };
}

function runPush(bytes: Uint8Array, chunkSize: number, emitWhitespace: boolean): RoundResult {
  const lexer = new IncrementalLexer({ emitWhitespace });
  let tokens = 0;
  const start = performance.now();
  for (let offset = 0; offset < bytes.length; offset += chunkSize) {
    tokens += lexer.push(bytes.subarray(offset, Math.min(offset + chunkSize, bytes.length))).length;
  }
  const finished = lexer.finish();
  tokens += finished.tokens.length;
  return {
    ms: performance.now() - start,
    cpuMs: 0,
    tokens,
    diagnostics: finished.diagnostics.length,
    stateBytes: lexer.stateBytes(),
  };
}

function summarize(label: string, rounds: RoundResult[], bytes: number): { median: number; best: number; cpuMedian: number; final: RoundResult } {
  const wall = rounds.map((run) => bytes / 1024 / 1024 / (run.ms / 1000));
  const cpu = rounds.filter((run) => run.cpuMs > 0).map((run) => bytes / 1024 / 1024 / (run.cpuMs / 1000));
  const result = { median: median(wall), best: Math.max(...wall), cpuMedian: cpu.length ? median(cpu) : 0, final: rounds[rounds.length - 1] };
  console.log(`${label} wall MB/s: ${wall.map((value) => value.toFixed(1)).join(', ')}`);
  if (cpu.length) console.log(`  per-CPU-second median: ${result.cpuMedian.toFixed(1)}`);
  console.log(`  wall median=${result.median.toFixed(1)} best=${result.best.toFixed(1)} tokens=${result.final.tokens} diagnostics=${result.final.diagnostics} stateBytes=${result.final.stateBytes}`);
  return result;
}

function normalize(tokens: Token[]): Array<[string, number, number]> {
  return tokens.map((token) => [token.kind, token.start, token.end]);
}

function main(): void {
  const feature = buildCorpus(FEATURE_UNIT, CORPUS_BYTES);
  const steady = buildCorpus(STEADY_UNIT, CORPUS_BYTES);
  console.log(`corpora: feature ${(feature.length / 1024 / 1024).toFixed(0)} MiB (dense constructs), steady ${(steady.length / 1024 / 1024).toFixed(0)} MiB (realistic density); chunk ${CHUNK_BYTES / 1024} KiB`);

  // Warmup / JIT.
  const warm = feature.subarray(0, 8 * 1024 * 1024);
  runSink(warm, CHUNK_BYTES, true);
  runPush(warm, CHUNK_BYTES, false);
  runSink(steady.subarray(0, 8 * 1024 * 1024), CHUNK_BYTES, true);

  // Correctness on a unit-aligned feature head: the unit is balanced, so no
  // diagnostics and whole vs chunked token streams must match exactly.
  const unitLength = new TextEncoder().encode(FEATURE_UNIT).length;
  const head = feature.subarray(0, unitLength * 32);
  const whole = tokenize(head);
  const chunked = (() => {
    const lexer = new IncrementalLexer();
    const all: Token[] = [];
    for (let offset = 0; offset < head.length; offset += 4096) {
      all.push(...lexer.push(head.subarray(offset, offset + 4096)));
    }
    all.push(...lexer.finish().tokens);
    return all;
  })();
  const equivalenceOk = JSON.stringify(normalize(whole)) === JSON.stringify(normalize(chunked));
  const headDiagnostics = tokenizeDetailed(head).diagnostics;
  console.log(`equivalence (whole vs 4KiB chunks, unit-aligned head): ${equivalenceOk ? 'PASS' : 'FAIL'} (${whole.length} tokens)`);
  console.log(`balanced feature-head diagnostics: ${headDiagnostics.length}`);
  if (!equivalenceOk || headDiagnostics.length !== 0) {
    process.exitCode = 1;
    return;
  }

  // Headline gate first, in a fresh JIT-warm state: realistic steady-state
  // corpus, allocation-free sink with the default full token stream (whitespace
  // tokens included) and a minimal counting sink.
  const steadyRounds = Array.from({ length: 8 }, () => runSink(steady, CHUNK_BYTES, true));
  const steadyResult = summarize('STEADY sink full stream (gate)', steadyRounds, steady.length);

  // Feature-dense adversarial stress throughput (informational; very high token
  // density and every tricky construct repeated).
  const featureLean = summarize('feature sink lexical (no ws)', Array.from({ length: 5 }, () => runSink(feature, CHUNK_BYTES, false)), feature.length);
  const featureFull = summarize('feature sink full stream (ws)', Array.from({ length: 3 }, () => runSink(feature, CHUNK_BYTES, true)), feature.length);
  summarize('feature push() Token[]', Array.from({ length: 3 }, () => runPush(feature, CHUNK_BYTES, false)), feature.length);
  const featureDiagnostics = featureLean.final.diagnostics + featureFull.final.diagnostics;

  // State budget at peak stack depth (unclosed nesting keeps every frame).
  const depth = 4096;
  const nested = new TextEncoder().encode('{'.repeat(depth));
  const nestedLexer = new IncrementalLexer();
  nestedLexer.push(nested);
  const nestedFinish = nestedLexer.finish();
  const nestedStateBytes = nestedLexer.stateBytes();
  console.log(`deep unclosed nesting depth=${depth} stateBytes=${nestedStateBytes} diagnostics=${nestedFinish.diagnostics.length}`);

  const stateOk = steadyResult.final.stateBytes <= STATE_LIMIT && nestedStateBytes <= STATE_LIMIT;
  const perfOk = steadyResult.median >= TARGET_MBPS;
  console.log(`resident state <= 64 KiB: ${stateOk ? 'PASS' : 'FAIL'} (steady run ${steadyResult.final.stateBytes} / deep stack ${nestedStateBytes} bytes)`);
  console.log(`steady-state throughput median >= ${TARGET_MBPS} MB/s: ${perfOk ? 'PASS' : 'FAIL'} (${steadyResult.median.toFixed(1)})`);
  if (!stateOk || !perfOk || steadyResult.final.diagnostics !== 0 || featureDiagnostics !== 0) {
    process.exitCode = 1;
  }
}

main();
