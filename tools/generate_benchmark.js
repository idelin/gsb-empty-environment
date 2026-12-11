#!/usr/bin/env node

const fs = require('node:fs');

const header = [
  'data_large_bench',
  'LOOP_',
  '_atom_site.group_PDB',
  '_atom_site.id',
  '_atom_site.type_symbol',
  '_atom_site.label_atom_id',
  '_atom_site.label_alt_id',
  '_atom_site.label_comp_id',
  '_atom_site.label_asym_id',
  '_atom_site.label_seq_id',
  '_atom_site.Cartn_x',
  '_atom_site.Cartn_y',
  '_atom_site.Cartn_z',
  '_atom_site.occupancy',
  ''
].join('\n');

function main() {
  const output = process.argv[2];
  const rowCount = Number(process.argv[3] ?? 1_000_000);
  if (!output || !Number.isSafeInteger(rowCount) || rowCount <= 0) {
    console.error('Usage: generate_benchmark.js <output.cif> [rows]');
    return 2;
  }

  const started = performance.now();
  const fd = fs.openSync(output, 'w');
  try {
    fs.writeSync(fd, header);
    let batch = [];
    for (let row = 1; row <= rowCount; row += 1) {
      const sequence = (row % 9999) + 1;
      const x = (row * 0.001).toFixed(6);
      const y = (-row * 0.002).toFixed(6);
      const z = (row * 0.003).toFixed(6);
      batch.push(`ATOM ${row} N CA A ALA A ${sequence} ${x} ${y} ${z} 0.950\n`);
      if (batch.length >= 20_000) {
        fs.writeSync(fd, batch.join(''));
        batch = [];
      }
    }
    if (batch.length > 0) fs.writeSync(fd, batch.join(''));
  } finally {
    fs.closeSync(fd);
  }

  const size = fs.statSync(output).size;
  const seconds = (performance.now() - started) / 1000;
  console.log(
    `path=${output} bytes=${size} MiB=${(size / 1048576).toFixed(1)} ` +
      `rows=${rowCount} seconds=${seconds.toFixed(2)}`
  );
  return 0;
}

process.exit(main());
