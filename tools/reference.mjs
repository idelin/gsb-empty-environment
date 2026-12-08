#!/usr/bin/env node
// Independent reference oracle + end-to-end checker for the C++ BPE engine.
//
// It generates canonical ordered-merge vocab files (the same on-disk format
// documented in docs/FORMAT.md), implements the literal full-scan reference
// semantics in JavaScript, drives the built `bpe` CLI, and compares token id
// streams AND byte offsets exactly. It also times the CLI on a multi-MB
// fixture. No network or third-party packages are used.

import { execFileSync } from 'node:child_process';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';

const ROOT = path.resolve(new URL('..', import.meta.url).pathname);
const TMP = process.env.TMPDIR || os.tmpdir();
const CLI = process.env.BPE_CLI || path.join(ROOT, 'build', 'bpe');

function mulberry32(seed) {
  let a = seed >>> 0;
  return function () {
    a |= 0;
    a = (a + 0x6d2b79f5) | 0;
    let t = Math.imul(a ^ (a >>> 15), 1 | a);
    t = (t + Math.imul(t ^ (t >>> 7), 61 | t)) ^ t;
    return ((t ^ (t >>> 14)) >>> 0) / 4294967296;
  };
}

// ---- vocab parsing (binary/latin1 view: char code == byte value) ---------

function decodeLiteral(field) {
  let out = '';
  let i = 0;
  while (i < field.length) {
    const ch = field[i];
    if (ch !== '\\' || i + 1 >= field.length) {
      out += ch;
      ++i;
      continue;
    }
    const esc = field[i + 1];
    if (esc === 'n') { out += '\n'; i += 2; }
    else if (esc === 'r') { out += '\r'; i += 2; }
    else if (esc === 't') { out += '\t'; i += 2; }
    else if (esc === '0') { out += '\0'; i += 2; }
    else if (esc === '\\') { out += '\\'; i += 2; }
    else if (esc === 'x') {
      const byte = parseInt(field.slice(i + 2, i + 4), 16);
      if (Number.isNaN(byte)) throw new Error('bad \\x escape in ' + field);
      out += String.fromCharCode(byte);
      i += 4;
    } else if (esc === 'u') {
      const cp = parseInt(field.slice(i + 2, i + 6), 16);
      const buf = Buffer.from(String.fromCodePoint(cp), 'utf8');
      out += buf.toString('latin1');
      i += 6;
    } else {
      out += esc;
      i += 2;
    }
  }
  return out;
}

function parseVocab(contentLatin1) {
  const rules = []; // {a,b,out,rank}
  const pieceToId = new Map();
  for (let b = 0; b < 256; ++b) pieceToId.set(String.fromCharCode(b), b);
  const lines = contentLatin1.split('\n');
  let lineNo = 0;
  for (let rawLine of lines) {
    ++lineNo;
    if (rawLine.endsWith('\r')) rawLine = rawLine.slice(0, -1);
    const trimmed = rawLine.trim();
    if (!trimmed || trimmed.startsWith('#')) continue;
    const fields = trimmed.split(/[ \t\v\f]+/).filter(Boolean);
    const rank = rules.length;
    if (fields.length === 3 && fields.every((f) => /^\d+$/.test(f))) {
      const [a, b, out] = fields.map(Number);
      rules.push({ a, b, out, rank });
    } else if (fields.length === 2 || fields.length === 3) {
      const left = decodeLiteral(fields[0]);
      const right = decodeLiteral(fields[1]);
      const li = pieceToId.get(left);
      const ri = pieceToId.get(right);
      if (li === undefined || ri === undefined) {
        // Numeric id-pair shorthand "<a> <b>".
        if (fields.length === 2 && /^\d+$/.test(fields[0]) &&
            /^\d+$/.test(fields[1])) {
          rules.push({ a: Number(fields[0]), b: Number(fields[1]),
                       out: 256 + rank, rank });
          continue;
        }
        throw new Error(`vocab line ${lineNo}: unresolved pieces`);
      }
      const out = fields.length === 3 && /^\d+$/.test(fields[2])
        ? Number(fields[2])
        : 256 + rank;
      rules.push({ a: li, b: ri, out, rank });
      pieceToId.set(left + right, out);
    } else {
      throw new Error(`vocab line ${lineNo}: bad field count`);
    }
  }
  const pairRank = new Map();
  for (const rule of rules) pairRank.set(`${rule.a},${rule.b}`, rule);
  return { rules, pairRank };
}

// ---- reference semantics: full scan, min (rank, leftmost), one merge --

function naiveEncode(buffer, vocab) {
  const seq = [];
  for (let i = 0; i < buffer.length; ++i) {
    seq.push({ id: buffer[i], start: i, end: i + 1 });
  }
  const { pairRank } = vocab;
  while (seq.length >= 2) {
    let bestRank = Infinity;
    let bestPos = -1;
    let bestOut = 0;
    for (let i = 0; i + 1 < seq.length; ++i) {
      const rule = pairRank.get(`${seq[i].id},${seq[i + 1].id}`);
      if (rule && rule.rank < bestRank) {
        bestRank = rule.rank;
        bestPos = i;
        bestOut = rule.out;
      }
    }
    if (bestPos < 0) break;
    seq[bestPos].id = bestOut;
    seq[bestPos].end = seq[bestPos + 1].end;
    seq.splice(bestPos + 1, 1);
  }
  return seq.map((n) => [n.id, n.start, n.end]);
}

function runCli(vocabPath, textPath, format = 'tsv') {
  const stdout = execFileSync(
    CLI, ['encode', '-v', vocabPath, '-i', textPath, '-f', format],
    { encoding: 'utf8', maxBuffer: 1 << 30 });
  const tokens = [];
  for (const line of stdout.split('\n')) {
    if (!line.trim()) continue;
    const parts = line.split('\t').map(Number);
    tokens.push(parts);
  }
  return tokens;
}

// ---- fixture generation ---------------------------------------------------

function serializePiece(pieceLatin1) {
  let out = '';
  for (let i = 0; i < pieceLatin1.length; ++i) {
    const code = pieceLatin1.charCodeAt(i);
    const safe = code >= 0x21 && code <= 0x7e && code !== 0x5c;
    if (safe) out += String.fromCharCode(code);
    else out += '\\x' + code.toString(16).padStart(2, '0');
  }
  return out;
}

const FRAGMENTS = [
  'the', 'quick', 'brown', 'fox', 'jumps', 'over', 'lazy', 'dog',
  'hello', 'world', 'token', 'merge', 'priority', 'vocab', 'byte',
  'offset', 'stream', 'engine', 'throughput', 'whitespace', 'batch',
  '人工智能', '子词合并', '分词引擎', '字节偏移', '高频空白',
  'café', 'naïve', 'résumé', 'привет', 'мир', 'مرحبا', '😀', '🚀',
  '2026', '180', '0123456789'
];

function generateVocabFile(rulesTarget, seed) {
  const rnd = mulberry32(seed);
  const registry = new Map();
  for (let b = 0; b < 256; ++b) registry.set(String.fromCharCode(b), b);
  const lines = ['# generated canonical ordered BPE merge vocabulary'];
  const idRules = [];
  const usedPairs = new Set();
  let nextResult = 256;

  const ensureChain = (utf8Piece) => {
    const piece = Buffer.from(utf8Piece, 'utf8').toString('latin1');
    let prefix = '';
    let currentId = 0;
    let have = false;
    for (const ch of piece) {
      prefix += ch;
      const existing = registry.get(prefix);
      if (existing !== undefined) {
        currentId = existing;
        have = true;
        continue;
      }
      const byteId = ch.charCodeAt(0);
      if (!have) { currentId = byteId; have = true; continue; }
      const rank = idRules.length;
      const resultId = 256 + rank;
      const key = `${currentId},${byteId}`;
      if (usedPairs.has(key)) continue;
      usedPairs.add(key);
      idRules.push({ a: currentId, b: byteId, out: resultId, rank });
      lines.push(`${serializePiece(prefix.slice(0, -1))} ${serializePiece(ch)}`);
      // The line's two fields are the pre-extension prefix token and the byte.
      // (serializePiece(prefix.slice(0,-1)) is the left piece string.)
      registry.set(prefix, resultId);
      nextResult = resultId + 1;
      currentId = resultId;
    }
  };
  for (const f of FRAGMENTS) ensureChain(f);

  while (idRules.length < rulesTarget) {
    const rank = idRules.length;
    const pool = 256 + rank;
    const a = Math.floor(rnd() * pool);
    const b = Math.floor(rnd() * pool);
    const key = `${a},${b}`;
    if (usedPairs.has(key)) continue;
    usedPairs.add(key);
    const out = 256 + rank;
    idRules.push({ a, b, out, rank });
    lines.push(`${a} ${b} ${out}`);
  }
  return { content: lines.join('\n') + '\n', idRules };
}

function generateText(targetBytes, seed, { longRuns = true } = {}) {
  const rnd = mulberry32(seed);
  const words = ['the', 'quick', 'brown', 'fox', 'jumps', 'over', 'lazy',
    'dog', 'hello', 'world', 'bpe', 'token', 'merge', 'engine', 'batch',
    'throughput', 'multilingual', 'whitespace'];
  const multi = ['人工智能子词合并分词引擎', 'café naïve résumé',
    'привет мир спасибо', 'مرحبا العالم', '😀🚀🧠'];
  const chunks = [];
  let size = 0;
  while (size < targetBytes) {
    const choice = rnd();
    let piece;
    if (choice < 0.68) piece = words[Math.floor(rnd() * words.length)];
    else if (choice < 0.88) piece = multi[Math.floor(rnd() * multi.length)];
    else piece = rnd() < 0.5 ? ' ' : '\n';
    chunks.push(piece);
    size += Buffer.byteLength(piece, 'utf8');
    const sep = rnd() < 0.5 ? ' ' : (rnd() < 0.5 ? '\n' : '\t');
    chunks.push(sep);
    size += 1;
  }
  if (longRuns) {
    chunks.push('a'.repeat(20000));
    chunks.push('中'.repeat(3000));
    chunks.push(Buffer.from([0xff, 0xfe, 0x80, 0xe4, 0xb8, 0xf0, 0x9f, 0x98]));
  }
  return Buffer.concat(chunks.map((c) => Buffer.isBuffer(c) ? c : Buffer.from(c, 'utf8')));
}

function assertSame(actual, expected, label) {
  if (actual.length !== expected.length) {
    throw new Error(`${label}: count mismatch cli=${actual.length} oracle=${expected.length}`);
  }
  for (let i = 0; i < expected.length; ++i) {
    const [id, s, e] = expected[i];
    const [aid, as, ae] = actual[i];
    if (aid !== id || as !== s || ae !== e) {
      throw new Error(`${label}: token ${i} mismatch cli=[${aid},${as},${ae}] oracle=[${id},${s},${e}]`);
    }
  }
  console.log(`  PASS ${label}: ${expected.length} tokens exact`);
}

function e2e() {
  fs.mkdirSync(TMP, { recursive: true });
  const stamp = `${process.pid}-${Date.now()}`;

  // 1) Full 100k vocab vs independent JS oracle on a small mixed stream.
  const vocab = generateVocabFile(100000, 0xa258a881);
  const vocabPath = path.join(TMP, `bpe-oracle-vocab-${stamp}.txt`);
  fs.writeFileSync(vocabPath, vocab.content, 'latin1');
  const text = generateText(1500, 0x1234, { longRuns: false });
  const adversarial = Buffer.concat([
    Buffer.from('a'.repeat(128), 'utf8'),
    Buffer.from('中'.repeat(32), 'utf8'),
    Buffer.from([0xff, 0xfe, 0x80, 0xe4, 0xb8, 0xf0, 0x9f, 0x98])
  ]);
  const textWithEdges = Buffer.concat([text, adversarial]);
  const textPath = path.join(TMP, `bpe-oracle-text-${stamp}.bin`);
  fs.writeFileSync(textPath, textWithEdges);
  const parsed = parseVocab(fs.readFileSync(vocabPath, 'latin1'));
  if (parsed.rules.length !== 100000) {
    throw new Error('vocab rule count ' + parsed.rules.length);
  }
  const expected = naiveEncode(textWithEdges, parsed);
  const actual = runCli(vocabPath, textPath);
  assertSame(actual, expected, `100k-vocab/${textWithEdges.length}B-text`);

  // 2) Independent E2E fuzz through the real CLI on tiny adversarial cases.
  for (let tc = 0; tc < 40; ++tc) {
    const rnd = mulberry32(0x1000 + tc);
    const ruleCount = 1 + Math.floor(rnd() * 70);
    const lines = ['# fuzz vocab'];
    const localRules = [];
    const seen = new Set();
    const alphabet = [0x61, 0x62, 0x63, 0x20, 0x0a, 0xe4, 0xb8, 0xad,
      0xf0, 0x9f, 0xff, 0x00];
    const idPool = [0, 1, 2, 32, 97, 98, 99, 10];
    for (let r = 0; r < ruleCount; ++r) {
      if (rnd() < 0.5) {
        const a = idPool[Math.floor(rnd() * idPool.length)];
        const b = idPool[Math.floor(rnd() * idPool.length)];
        const key = `${a},${b}`;
        if (seen.has(key)) { --r; continue; }
        seen.add(key);
        lines.push(`${a} ${b} ${256 + r}`);
        localRules.push({ a, b, out: 256 + r, rank: r });
      } else {
        const ba = alphabet[Math.floor(rnd() * alphabet.length)];
        const bb = alphabet[Math.floor(rnd() * alphabet.length)];
        const la = '\\x' + ba.toString(16).padStart(2, '0');
        const lb = '\\x' + bb.toString(16).padStart(2, '0');
        lines.push(`${la} ${lb}`);
        localRules.push({ a: ba, b: bb, out: 256 + r, rank: r });
      }
    }
    const vpath = path.join(TMP, `bpe-fuzz-v-${stamp}-${tc}.txt`);
    const tpath = path.join(TMP, `bpe-fuzz-t-${stamp}-${tc}.bin`);
    fs.writeFileSync(vpath, lines.join('\n') + '\n', 'latin1');
    const len = Math.floor(rnd() * 220);
    const buf = Buffer.alloc(len);
    for (let i = 0; i < len; ++i) {
      buf[i] = rnd() < 0.7
        ? alphabet[Math.floor(rnd() * alphabet.length)]
        : Math.floor(rnd() * 256);
    }
    fs.writeFileSync(tpath, buf);
    const pv = parseVocab(fs.readFileSync(vpath, 'latin1'));
    const exp = naiveEncode(buf, pv);
    const got = runCli(vpath, tpath);
    assertSame(got, exp, `cli-fuzz-${tc} (K=${ruleCount},N=${len})`);
    fs.unlinkSync(vpath);
    fs.unlinkSync(tpath);
  }

  // 3) Multi-MB CLI throughput including process startup + vocab load.
  const bigVocab = generateVocabFile(100000, 0x777);
  const bigVPath = path.join(TMP, `bpe-big-vocab-${stamp}.txt`);
  const bigTPath = path.join(TMP, `bpe-big-text-${stamp}.bin`);
  fs.writeFileSync(bigVPath, bigVocab.content, 'latin1');
  const bigText = generateText(2 * 1024 * 1024, 0x999);
  fs.writeFileSync(bigTPath, bigText);
  for (let i = 0; i < 3; ++i) {
    const t0 = process.hrtime.bigint();
    const out = execFileSync(CLI,
      ['encode', '-v', bigVPath, '-i', bigTPath, '-f', 'ids'],
      { encoding: 'utf8', maxBuffer: 1 << 30 });
    const dt = Number(process.hrtime.bigint() - t0) / 1e9;
    const mib = bigText.length / (1024 * 1024);
    const lineCount = out.split('\n').filter((l) => l.trim()).length;
    console.log(`  CLI run ${i}: ${bigText.length} bytes, ${lineCount} ids, ${dt.toFixed(3)} s, ${(mib / dt).toFixed(1)} MiB/s (incl. vocab load)`);
  }

  fs.unlinkSync(vocabPath);
  fs.unlinkSync(textPath);
  fs.unlinkSync(bigVPath);
  fs.unlinkSync(bigTPath);
  console.log('\nreference.mjs E2E: ALL CHECKS PASSED');
}

const command = process.argv[2] || 'e2e';
if (command === 'e2e') e2e();
else if (command === 'gen') {
  const v = generateVocabFile(Number(process.argv[3] || 100000), 1);
  fs.writeFileSync(process.argv[4] || 'vocab.txt', v.content, 'latin1');
  const t = generateText(Number(process.argv[5] || 2 * 1024 * 1024), 2);
  fs.writeFileSync(process.argv[6] || 'text.bin', t);
  console.log('wrote vocab and text');
} else {
  console.error('unknown command', command);
  process.exit(1);
}
