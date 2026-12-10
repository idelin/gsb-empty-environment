'use strict';

const { spawnSync } = require('child_process');
const fs = require('fs');
const path = require('path');

const root = path.resolve(__dirname, '..');
const buildDir = path.join(root, 'build');
const outFile = path.join(buildDir, 'viterbi_native.node');

function findClang() {
  const candidates = [
    process.env.CC,
    '/Library/Developer/CommandLineTools/usr/bin/clang',
    '/usr/bin/clang',
    'clang',
  ].filter(Boolean);
  for (const candidate of candidates) {
    const probe = spawnSync(candidate, ['--version'], { encoding: 'utf8' });
    if (probe.status === 0) return candidate;
  }
  throw new Error('no working C compiler (clang) found');
}

function build() {
  fs.mkdirSync(buildDir, { recursive: true });
  const clang = findClang();
  const baseFlags = [
    '-O3',
    '-std=c11',
    '-fPIC',
    '-arch',
    process.arch,
  ];
  const fastObj = path.join(buildDir, 'viterbi_fast.o');
  const compileFast = spawnSync(clang, [
    ...baseFlags,
    '-c',
    path.join(root, 'native', 'viterbi_fast.c'),
    '-o',
    fastObj,
  ], { encoding: 'utf8' });
  if (compileFast.status !== 0) {
    throw new Error(`fast kernel compile failed:\n${compileFast.stderr || compileFast.stdout}`);
  }
  const args = [
    ...baseFlags,
    '-undefined',
    'dynamic_lookup',
    '-dynamiclib',
    '-I',
    path.join(root, 'deps'),
    path.join(root, 'native', 'viterbi_kernel.c'),
    path.join(root, 'native', 'viterbi_napi.c'),
    fastObj,
    '-o',
    outFile,
    '-lm',
  ];
  const proc = spawnSync(clang, args, { encoding: 'utf8' });
  if (proc.status !== 0) {
    throw new Error(`native build failed:\n${proc.stderr || proc.stdout}`);
  }
  return outFile;
}

if (require.main === module) {
  const file = build();
  console.log(`built ${path.relative(root, file)}`);
}

module.exports = { build, outFile };
