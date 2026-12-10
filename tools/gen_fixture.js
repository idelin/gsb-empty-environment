#!/usr/bin/env node
// Dev-only fixture generator for probing tar sparse/PAX semantics against bsdtar.
'use strict';
const fs = require('fs');
const path = require('path');

function octField(value, len) {
  let s = BigInt(value).toString(8);
  if (s.length > len - 1) throw new Error(`octal overflow ${value} in ${len}`);
  return s.padStart(len - 1, '0') + '\0';
}

function makeHeader(o) {
  const b = Buffer.alloc(512, 0);
  const write = (s, off, len) => {
    const buf = Buffer.from(String(s), 'utf8');
    if (buf.length > len) throw new Error(`field too long at ${off}: ${s}`);
    buf.copy(b, off);
  };
  write(o.name ?? '', 0, 100);
  write(octField(o.mode ?? 0o644, 8), 100, 8);
  write(octField(o.uid ?? 0, 8), 108, 8);
  write(octField(o.gid ?? 0, 8), 116, 8);
  write(octField(o.size ?? 0, 12), 124, 12);
  write(octField(o.mtime ?? 0, 12), 136, 12);
  b.fill(0x20, 148, 156);
  b[156] = (o.type ?? '0').charCodeAt(0);
  write(o.linkname ?? '', 157, 100);
  write(o.magic ?? 'ustar\0', 257, 6);
  write(o.version ?? '00', 263, 2);
  write(o.uname ?? '', 265, 32);
  write(o.gname ?? '', 297, 32);
  write(octField(o.devmajor ?? 0, 8), 329, 8);
  write(octField(o.devminor ?? 0, 8), 337, 8);
  write(o.prefix ?? '', 345, 155);
  let sum = 0;
  for (let i = 0; i < 512; i++) sum += b[i];
  write(sum.toString(8).padStart(6, '0') + '\0 ', 148, 8);
  return b;
}

function paxRecord(key, value) {
  const rest = ` ${key}=${value}\n`;
  let len = 1 + rest.length;
  while (String(len).length + rest.length !== len) len = String(len).length + rest.length;
  return Buffer.from(String(len) + rest, 'utf8');
}

function paxPayload(records) {
  return Buffer.concat(records.map(([k, v]) => paxRecord(k, v)));
}

function pad512(buf) {
  const rem = buf.length % 512;
  return rem === 0 ? buf : Buffer.concat([buf, Buffer.alloc(512 - rem)]);
}

function buildArchive(parts) {
  const chunks = [];
  for (const p of parts) chunks.push(p);
  chunks.push(Buffer.alloc(1024));
  return Buffer.concat(chunks);
}

function paxEntry(targetName, records, paxName) {
  const payload = paxPayload(records);
  const h = makeHeader({ name: paxName ?? `PaxHeaders/${targetName}`, type: 'x', size: payload.length, mode: 0o644 });
  return [h, pad512(payload)];
}

function sparseFixture(outFile, opts = {}) {
  const extents = opts.extents ?? [[0, 10], [1024, 20]];
  const datas = opts.datas ?? [Buffer.from('AAAAAAAAAA'), Buffer.from('BBBBBBBBBBBBBBBBBBBB')];
  const map = extents.map(([o, s]) => `${o},${s}`).join(',');
  const records = [['GNU.sparse.map', map]];
  if (opts.realsize !== undefined) records.push(['GNU.sparse.realsize', String(opts.realsize)]);
  if (opts.sparseSize !== undefined) records.push(['GNU.sparse.size', String(opts.sparseSize)]);
  if (opts.extraPax) records.push(...opts.extraPax);
  const sumData = extents.reduce((a, [, s]) => a + s, 0);
  const parts = [];
  parts.push(...paxEntry(opts.name ?? 'sparse.dat', records));
  parts.push(makeHeader({
    name: opts.name ?? 'sparse.dat',
    type: opts.type ?? 'S',
    size: opts.headerSize ?? sumData,
    mode: 0o644,
  }));
  for (const d of datas) parts.push(d);
  parts.push(Buffer.alloc((512 - (sumData % 512)) % 512));
  fs.writeFileSync(outFile, buildArchive(parts));
  console.log('wrote', outFile, fs.statSync(outFile).size, 'map=', map, 'sumData=', sumData);
}

if (require.main === module) {
  const outDir = process.argv[2] || process.env.TMPDIR || '.';
  sparseFixture(path.join(outDir, 'sp_map_S.tar'));
  sparseFixture(path.join(outDir, 'sp_map_reg.tar'), { type: '0' });
  sparseFixture(path.join(outDir, 'sp_map_real.tar'), { realsize: 2048 });
  sparseFixture(path.join(outDir, 'sp_map_pad.tar'), { headerSize: 512 });
}
module.exports = { makeHeader, paxRecord, paxPayload, pad512, buildArchive, paxEntry, sparseFixture };
