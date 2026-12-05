// Generates dual-class test fixtures for the zstd-audit library.
//
// The detector library itself is pure C++17 with zero dependencies; this
// script is DEV-ONLY tooling. It uses the Zstandard codec bundled with
// Node.js (zlib.zstdCompressSync, reference libzstd) to produce real,
// RFC 8878-conformant frames, then emits:
//   - tests/generated_fixtures.hpp  (byte arrays embedded in C++ tests)
//   - tests/fixtures/<name>.zst     (raw files for the CLI / manual checks)
//
// Regenerate with:  node tools/gen_fixtures.mjs   (Node >= 22.15 / 23)
import zlib from 'node:zlib';
import { mkdirSync, writeFileSync } from 'node:fs';
import { dirname, join } from 'node:path';
import { fileURLToPath } from 'node:url';

const root = join(dirname(fileURLToPath(import.meta.url)), '..');
const fixDir = join(root, 'tests', 'fixtures');
mkdirSync(fixDir, { recursive: true });
const ZC = zlib.constants;

function lcgBytes(n, seed = 0x12345678) {
  const out = Buffer.alloc(n);
  let s = seed >>> 0;
  for (let i = 0; i < n; i++) {
    s = (Math.imul(s, 1103515245) + 12345) >>> 0;
    out[i] = (s >>> 16) & 0xff;
  }
  return out;
}

function constantBytes(n, byte = 0x5a) {
  return Buffer.alloc(n, byte);
}

function periodicBytes(period, repeats) {
  const pat = lcgBytes(period, 0x9e3779b9);
  return Buffer.concat(Array.from({ length: repeats }, () => pat));
}

function proseBytes(targetLen) {
  const words = ('the quick brown fox jumps over the lazy dog while the zstandard ' +
    'encoder scans every block and validates huffman kraft weights and fse ' +
    'probability distributions before any decompression allocates memory. ' +
    'security boundary agents must audit magic numbers frame descriptors ' +
    'window sizes block headers literals sections and sequence tables. ').split(' ');
  const out = [];
  let i = 0;
  while (Buffer.concat(out).length < targetLen) {
    out.push(Buffer.from(words[i % words.length] + ((i % 7 === 0) ? ' ' : ' ')));
    if (i % 13 === 0) out.push(Buffer.from(` ${(i * 2654435761) >>> 0} `));
    i++;
    if (i > 200000) break;
  }
  return Buffer.concat(out);
}

function codeBytes(targetLen) {
  const lines = [
    'static uint32_t audit_frame(const uint8_t* p, size_t n, AuditReport* r) {',
    '    if (n < 4) return CODE_TRUNCATED;',
    '    uint32_t magic = le32(p);',
    '    if (magic == ZSTD_MAGIC) { return audit_standard(p, n, r); }',
    '    if (magic >= SKIPPABLE_MIN && magic <= SKIPPABLE_MAX) {',
    '        uint32_t len = le32(p + 4);',
    '        if (uint64_t(off) + 8 + len > n) return CODE_SKIP_TRUNC;',
    '    }',
    '    return CODE_BAD_MAGIC;',
    '}',
    'struct FseTable { unsigned log; int counts[64]; unsigned sum; };',
    'for (unsigned s = 0; s < maxSym; ++s) {',
    '    count = read_bits(nbits);',
    '    remaining -= count < 0 ? -count : count;',
    '    if (remaining < threshold) { --nbits; threshold >>= 1; }',
    '}',
    '// Kraft check: sum 2^(weight-1) must equal 2^tableLog',
    'weightTotal += (1u << weight) >> 1;',
    'if (weightTotal != (1u << tableLog)) reject(KRAFT_INVALID);',
  ];
  const out = [];
  let i = 0;
  while (Buffer.concat(out).length < targetLen) {
    out.push(Buffer.from(lines[i % lines.length] + '\n'));
    i++;
    if (i > 200000) break;
  }
  return Buffer.concat(out);
}

function skippableFrame(payload, magicVariant = 0x184d2a50) {
  const out = Buffer.alloc(8 + payload.length);
  out.writeUInt32LE(magicVariant >>> 0, 0);
  out.writeUInt32LE(payload.length, 4);
  payload.copy(out, 8);
  return out;
}

function compress(payload, opts = {}) {
  const frame = zlib.zstdCompressSync(payload, opts);
  const back = zlib.zstdDecompressSync(frame);
  if (!back.equals(payload)) throw new Error('fixture roundtrip failed');
  return frame;
}

const fixtures = [];
const add = (name, data, note) => fixtures.push({ name, data, note });

add('empty_content', compress(Buffer.alloc(0)), 'empty input -> single empty raw block');
add('tiny_raw5', compress(Buffer.from([0x0b, 0x30, 0x55, 0x7a, 0x9f]), { level: 1 }), '5 bytes -> raw block');
add('prose_l1', compress(proseBytes(60000), { level: 1 }), 'varied prose, fast level');
add('prose_l9', compress(proseBytes(120000), { level: 9 }), 'varied prose, default-ish level');
add('prose_l19', compress(proseBytes(200000), { level: 19 }), 'varied prose, max level');
add('code_l9', compress(codeBytes(120000), { level: 9 }), 'source-code-like alphabet');
add('random_128k', compress(lcgBytes(131072), { level: 3 }), 'incompressible -> raw blocks');
add('constant_500k', compress(constantBytes(500000), { level: 9 }), 'constant -> RLE blocks, 128KiB split');
add('periodic_400k', compress(periodicBytes(256, 1600), { level: 9 }), '256-byte period -> long matches/repeat');
add('checksum_small', compress(proseBytes(4000), {
  level: 9,
  params: { [ZC.ZSTD_c_checksumFlag]: 1, [ZC.ZSTD_c_contentSizeFlag]: 1 },
}), 'content checksum flag set');
const winParams = { [ZC.ZSTD_c_contentSizeFlag]: 1 };
if (ZC.ZSTD_c_forceMaxWindow !== undefined) winParams[ZC.ZSTD_c_forceMaxWindow] = 1;
if (ZC.ZSTD_c_windowLog !== undefined) winParams[ZC.ZSTD_c_windowLog] = 12;
add('window_log12', compress(proseBytes(20000), { level: 9, params: winParams }), 'forced window descriptor (windowLog=12)');

const smallText = compress(Buffer.from('hello zstd audit boundary '.repeat(40), 'utf8'), { level: 9 });
const smallRand = compress(lcgBytes(2000, 0xabcdef01), { level: 1 });
add('skippable_only', skippableFrame(Buffer.from('audit-agent-skippable-payload', 'utf8')), 'one skippable frame');
add('multi_frame', Buffer.concat([
  smallText,
  skippableFrame(Buffer.from('between-frames-skip', 'utf8'), 0x184d2a5f),
  smallRand,
]), 'standard + skippable + standard concatenation');
add('skip_then_std', Buffer.concat([
  skippableFrame(Buffer.from('lead-skip', 'utf8'), 0x184d2a55),
  compress(Buffer.from('after skip frame data '.repeat(30), 'utf8'), { level: 9 }),
]), 'skippable first then standard');

// Write raw .zst files.
for (const f of fixtures) writeFileSync(join(fixDir, `${f.name}.zst`), f.data);

// Emit C++ header.
const ident = (s) => s.replace(/[^a-zA-Z0-9_]/g, '_');
let hpp = `// AUTO-GENERATED by tools/gen_fixtures.mjs — do not edit.
// Real RFC 8878 frames produced by the Zstandard codec bundled with Node.js.
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

namespace zstd_audit::test_fixtures {

struct Fixture {
    const char* name;
    const std::uint8_t* data;
    std::size_t size;
    const char* note;
};

`;
for (const f of fixtures) {
  const sym = `k_fixture_${ident(f.name)}`;
  hpp += `inline const std::uint8_t ${sym}[] = {\n`;
  for (let i = 0; i < f.data.length; i += 16) {
    const row = [...f.data.subarray(i, i + 16)].map((b) => `0x${b.toString(16).padStart(2, '0')}`).join(', ');
    hpp += `    ${row},\n`;
  }
  hpp += `};\n\n`;
}
hpp += `inline const std::vector<Fixture>& all_fixtures() {
    static const std::vector<Fixture> table = {
`;
for (const f of fixtures) {
  hpp += `        {"${f.name}", k_fixture_${ident(f.name)}, sizeof(k_fixture_${ident(f.name)}), "${f.note.replace(/"/g, '\\"')}"},\n`;
}
hpp += `    };
    return table;
}

inline const Fixture& find_fixture(const char* name) {
    for (const auto& f : all_fixtures()) {
        if (std::strcmp(f.name, name) == 0) return f;
    }
    return all_fixtures().front();
}

}  // namespace zstd_audit::test_fixtures
`;
writeFileSync(join(root, 'tests', 'generated_fixtures.hpp'), hpp);
console.log(`wrote ${fixtures.length} fixtures (${fixtures.reduce((a, f) => a + f.data.length, 0)} bytes) and tests/generated_fixtures.hpp`);
for (const f of fixtures) console.log(`  ${f.name}: ${f.data.length} bytes — ${f.note}`);
