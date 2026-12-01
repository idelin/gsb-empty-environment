#!/usr/bin/env node
// Independent end-to-end cross-check for the peauth C++ library.
//
// For every dumped fixture this script re-implements the Authenticode
// segmentation hash and the SpcIndirectDataContent digest extraction using
// Node's built-in crypto, then compares the result against the `pe_verify`
// CLI (which links the C++ library). Attack fixtures must be rejected.
//
// Usage: node scripts/crosscheck.mjs <fixture-dir> <pe_verify-binary>

import { spawnSync } from 'node:child_process';
import { createHash } from 'node:crypto';
import { readFileSync, readdirSync } from 'node:fs';
import { join } from 'node:path';

const fixtureDir = process.argv[2];
const peVerify = process.argv[3];

if (!fixtureDir || !peVerify) {
  console.error('usage: crosscheck.mjs <fixture-dir> <pe_verify-binary>');
  process.exit(2);
}

const SHA256_OID = Buffer.from([0x60, 0x86, 0x48, 0x01, 0x65, 0x03, 0x04, 0x02, 0x01]);

function parseTlv(buf, pos) {
  if (pos >= buf.length) return null;
  const tag = buf[pos];
  let p = pos + 1;
  let tagNumber = tag & 0x1f;
  if (tagNumber === 0x1f) {
    tagNumber = 0;
    let octet;
    do {
      octet = buf[p++];
      tagNumber = (tagNumber << 7) | (octet & 0x7f);
    } while (octet & 0x80);
  }
  const firstLen = buf[p++];
  let contentLength;
  if ((firstLen & 0x80) === 0) {
    contentLength = firstLen;
  } else {
    const n = firstLen & 0x7f;
    contentLength = 0;
    for (let i = 0; i < n; i += 1) contentLength = (contentLength << 8) | buf[p++];
  }
  const contentOffset = p;
  return {
    tag,
    tagNumber,
    offset: pos,
    contentOffset,
    contentLength,
    totalLength: p - pos + contentLength,
    end: p + contentLength,
  };
}

function children(buf, tlv) {
  const result = [];
  let pos = tlv.contentOffset;
  while (pos < tlv.end) {
    const child = parseTlv(buf, pos);
    if (!child || child.end > tlv.end) break;
    result.push(child);
    pos = child.end;
  }
  return result;
}

// Find the SHA-256 DigestInfo OCTET STRING anywhere in the PKCS#7 DER.
function extractDeclaredSha256(der) {
  const walk = (tlv) => {
    if (tlv.tag === 0x30) {
      const kids = children(der, tlv);
      const algId = kids[0];
      if (algId && algId.tag === 0x30) {
        const algKids = children(der, algId);
        const oid = algKids[0];
        if (oid && oid.tag === 0x06 &&
            der.subarray(oid.contentOffset, oid.end).equals(SHA256_OID)) {
          const digestOctets = kids[1];
          if (digestOctets && digestOctets.tag === 0x04 &&
              digestOctets.contentLength === 32) {
            return der.subarray(digestOctets.contentOffset, digestOctets.end).toString('hex');
          }
        }
      }
    }
    // Descend through constructed wrappers (e.g. [0] EXPLICIT) and through
    // OCTET STRINGs whose content is itself a DER SEQUENCE (eContent).
    const descend = (child) => {
      const found = walk(child);
      if (found) return found;
      if (child.tag === 0x04 && child.contentLength > 0 &&
          der[child.contentOffset] === 0x30) {
        const inner = parseTlv(der, child.contentOffset);
        if (inner) {
          const innerFound = walk(inner);
          if (innerFound) return innerFound;
        }
      }
      return null;
    };
    for (const kid of children(der, tlv)) {
      const found = descend(kid);
      if (found) return found;
    }
    return null;
  };
  const root = parseTlv(der, 0);
  return root ? walk(root) : null;
}

function referenceAuthenticodeHash(buf) {
  if (buf[0] !== 0x4d || buf[1] !== 0x5a) throw new Error('bad MZ');
  const elf = buf.readUInt32LE(0x3c);
  if (elf < 64 || elf + 26 > buf.length) throw new Error('bad e_lfanew');
  if (buf.toString('ascii', elf, elf + 4) !== 'PE\0\0') throw new Error('bad PE sig');
  const coff = elf + 4;
  const numSections = buf.readUInt16LE(coff + 2);
  const optSize = buf.readUInt16LE(coff + 16);
  const opt = coff + 20;
  const magic = buf.readUInt16LE(opt);
  if (magic !== 0x10b && magic !== 0x20b) throw new Error('bad magic');
  const sizeOfHeaders = buf.readUInt32LE(opt + 60);
  const checksumOff = opt + 64;
  const secDirOff = opt + (magic === 0x20b ? 144 : 128);
  const certOff = buf.readUInt32LE(secDirOff);
  const tableOff = opt + optSize;

  const sections = [];
  for (let i = 0; i < numSections; i += 1) {
    const sh = tableOff + i * 40;
    sections.push({
      rawPtr: buf.readUInt32LE(sh + 20),
      rawSize: buf.readUInt32LE(sh + 16),
    });
  }
  const ordered = [...sections].sort((a, b) => a.rawPtr - b.rawPtr);

  const hash = createHash('sha256');
  const updateRange = (off, len) => {
    if (len > 0) hash.update(buf.subarray(off, off + len));
  };
  updateRange(0, checksumOff);
  updateRange(checksumOff + 4, secDirOff - (checksumOff + 4));
  updateRange(secDirOff + 8, sizeOfHeaders - (secDirOff + 8));
  for (const s of ordered) {
    if (s.rawSize !== 0) updateRange(s.rawPtr, s.rawSize);
  }
  const remainderEnd = certOff !== 0 ? certOff : buf.length;
  let cursor = sizeOfHeaders;
  for (const s of ordered) {
    if (s.rawSize === 0) continue;
    const start = s.rawPtr;
    const end = start + s.rawSize;
    if (start > cursor) updateRange(cursor, start - cursor);
    if (end > cursor) cursor = end;
  }
  if (cursor < remainderEnd) updateRange(cursor, remainderEnd - cursor);

  // Extract the PKCS#7 DER from the WIN_CERTIFICATE at certOff.
  let declared = null;
  if (certOff !== 0) {
    const dwLength = buf.readUInt32LE(certOff);
    const der = buf.subarray(certOff + 8, certOff + dwLength);
    declared = extractDeclaredSha256(der);
  }
  return { computed: hash.digest('hex'), declared, certOff };
}

function runCli(file) {
  const result = spawnSync(peVerify, ['--json', file], { encoding: 'utf8' });
  let json = null;
  try {
    json = JSON.parse(result.stdout.trim().split('\n').pop());
  } catch {
    json = null;
  }
  return { status: result.status, stdout: result.stdout, stderr: result.stderr, json };
}

const validCases = new Set([
  'pe32_valid.bin',
  'pe32plus_valid.bin',
  'pe32_shuffled.bin',
  'pe32_preoverlay.bin',
]);
const attackExpectations = {
  'cve_padding_smuggle.bin': 'CVE-2013-3900',
  'overlay_after_cert.bin': 'physical end of file',
  'bad_elfanew.bin': 'e_lfanew',
};

let failures = 0;
const files = readdirSync(fixtureDir).filter((f) => f.endsWith('.bin')).sort();
for (const name of files) {
  const path = join(fixtureDir, name);
  const buf = readFileSync(path);
  const cli = runCli(path);

  if (validCases.has(name)) {
    const ref = referenceAuthenticodeHash(buf);
    const ok = cli.status === 0 && cli.json?.ok === true &&
      cli.json?.digestVerified === true &&
      cli.json?.computed === ref.computed &&
      cli.json?.declared === ref.declared &&
      ref.declared === ref.computed;
    console.log(`${ok ? 'PASS' : 'FAIL'} ${name}`);
    console.log(`       node computed = ${ref.computed}`);
    console.log(`       node declared = ${ref.declared}`);
    console.log(`       c++ computed  = ${cli.json?.computed ?? '<no json>'}`);
    console.log(`       c++ declared  = ${cli.json?.declared ?? '<no json>'}`);
    if (!ok) {
      failures += 1;
      console.log(`       cli status=${cli.status} stderr=${cli.stderr.trim()}`);
    }
  } else if (attackExpectations[name]) {
    const expectedSnippet = attackExpectations[name];
    const errorText = cli.json?.error ?? cli.stdout ?? cli.stderr;
    const ok = cli.status !== 0 && typeof errorText === 'string' &&
      errorText.includes(expectedSnippet);
    console.log(`${ok ? 'PASS' : 'FAIL'} ${name} (rejected, expects "${expectedSnippet}")`);
    console.log(`       cli status=${cli.status} error=${errorText.trim()}`);
    if (!ok) failures += 1;
  } else {
    console.log(`SKIP ${name} (no cross-check expectation)`);
  }
}

if (failures > 0) {
  console.error(`\nCROSSCHECK FAILED: ${failures} mismatch(es)`);
  process.exit(1);
}
console.log('\nCROSSCHECK OK: C++ library agrees with independent Node reference');
