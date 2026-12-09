import { performance } from 'node:perf_hooks';
import { JqLexer } from '../src/jq-stream-parser.ts';
import { JqStreamParser, parseJq } from '../src/jq-fast-stream.ts';

const sizeMb = Number(process.env.BENCH_MB ?? 4);
const mode = process.env.BENCH_MODE ?? 'chunks';
const chunkSize = Number(process.env.CHUNK ?? 4096);
const workload = process.env.WORKLOAD ?? 'simple';
const unit =
  workload === 'simple'
    ? '{ id: 7, value: (.value + 3), label: "item-\\(7)-é" } | .value? | @uri "tag-\\(7)"; '
      : workload === 'trivial'
        ? '1; '
    : 'def transform($index; $delta): { id: $index, value: (.value + $delta), label: "item-\\($index)-é" } ' +
      '| transform($index; 3) | .tags[]? | @uri "tag-\\($index)"; ';
const unitBytes = new TextEncoder().encode(unit).length;
const bytes = new TextEncoder().encode(unit.repeat(Math.ceil((sizeMb * 1024 * 1024) / unitBytes)));
console.log(`mode=${mode} bytes=${bytes.length}`);

if (mode === 'collect') {
  global.gc?.();
  const start = performance.now();
  const result = parseJq(bytes);
  const elapsed = performance.now() - start;
  console.log(`collect ${(bytes.length / 1024 / 1024 / (elapsed / 1000)).toFixed(2)} MB/s programs=${result.programs.length} tokens=${result.tokens.length} nodes=${result.nodes.length}`);
} else if (mode === 'byte') {
  global.gc?.();
  const parser = new JqStreamParser();
  const start = performance.now();
  for (let index = 0; index < bytes.length; index += 1) parser.push(Uint8Array.of(bytes[index] ?? 0));
  parser.finish();
  const elapsed = performance.now() - start;
  console.log(`byte ${(bytes.length / 1024 / 1024 / (elapsed / 1000)).toFixed(2)} MB/s`);
} else if (mode === 'lex') {
  global.gc?.();
  let tokens = 0;
  const lexer = new JqLexer(
    () => {
      tokens += 1;
    },
    () => {},
  );
  const start = performance.now();
  for (let offset = 0; offset < bytes.length; offset += chunkSize) {
    lexer.feed(bytes.subarray(offset, Math.min(bytes.length, offset + chunkSize)));
  }
  lexer.finish();
  const elapsed = performance.now() - start;
  console.log(`lex chunks=${chunkSize} ${(bytes.length / 1024 / 1024 / (elapsed / 1000)).toFixed(2)} MB/s tokens=${tokens}`);
} else {
  global.gc?.();
  const parser = new JqStreamParser();
  let programs = 0;
  const start = performance.now();
  for (let offset = 0; offset < bytes.length; offset += chunkSize) {
    const batch = parser.push(bytes.subarray(offset, Math.min(bytes.length, offset + chunkSize)));
    programs += batch.programs.length;
  }
  const finalBatch = parser.finish();
  programs += finalBatch.programs.length;
  const elapsed = performance.now() - start;
  console.log(`chunks=${chunkSize} ${(bytes.length / 1024 / 1024 / (elapsed / 1000)).toFixed(2)} MB/s programs=${programs}`);
}
