#!/usr/bin/env node
'use strict';

const fs = require('fs');
const path = require('path');

const sourcePath = process.argv[2] ||
  '/opt/homebrew/Cellar/go/1.24.2/libexec/src/vendor/golang.org/x/net/http2/hpack/tables.go';
const outputPath = process.argv[3] ||
  path.join(__dirname, '..', 'include', 'h2guard', 'huffman_table.hpp');

const source = fs.readFileSync(sourcePath, 'utf8');

function extractArray(name, type) {
  const marker = `var ${name} = [256]${type}{`;
  const start = source.indexOf(marker);
  if (start < 0) throw new Error(`missing ${marker}`);
  const bodyStart = source.indexOf('{', start) + 1;
  const bodyEnd = source.indexOf('}', bodyStart);
  if (bodyEnd < 0) throw new Error(`unterminated ${name}`);
  const body = source.slice(bodyStart, bodyEnd);
  return body.match(/0x[0-9a-fA-F]+|\b\d+\b/g) || [];
}

const codeTokens = extractArray('huffmanCodes', 'uint32');
const lengthTokens = extractArray('huffmanCodeLen', 'uint8');
if (codeTokens.length !== 256) throw new Error(`codes=${codeTokens.length}`);
if (lengthTokens.length !== 256) throw new Error(`lengths=${lengthTokens.length}`);

const codes = codeTokens.map((token) => Number.parseInt(token, 16));
const lengths = lengthTokens.map((token) => Number.parseInt(token, 10));
if (codes[0] !== 0x1ff8 || codes[255] !== 0x3ffffee || lengths[0] !== 13 || lengths[255] !== 26) {
  throw new Error('unexpected RFC table boundary values');
}

function emitArray(values, hex, perLine) {
  const lines = [];
  for (let i = 0; i < values.length; i += perLine) {
    const chunk = values.slice(i, i + perLine).map((value) => {
      if (hex) return `0x${value.toString(16)}u`;
      return `${value}u`;
    });
    lines.push(`    ${chunk.join(', ')}${i + perLine < values.length ? ',' : ''}`);
  }
  return lines.join('\n');
}

const output = [
  '#pragma once',
  '',
  '#include <array>',
  '#include <cstdint>',
  '',
  'namespace h2guard::detail {',
  '',
  '// RFC 7541 Appendix B canonical Huffman codes for symbols 0..255.',
  '// The EOS symbol is code 0x3fffffff in 30 bits and is handled separately.',
  'inline constexpr std::array<std::uint32_t, 256> kHuffmanCodes = {',
  emitArray(codes, true, 8),
  '};',
  '',
  'inline constexpr std::array<std::uint8_t, 256> kHuffmanCodeLengths = {',
  emitArray(lengths, false, 16),
  '};',
  '',
  'inline constexpr std::uint32_t kHuffmanEosCode = 0x3fffffffU;',
  'inline constexpr int kHuffmanEosLength = 30;',
  '',
  '} // namespace h2guard::detail',
  '',
].join('\n');

fs.mkdirSync(path.dirname(outputPath), { recursive: true });
fs.writeFileSync(outputPath, output);
console.log(`wrote ${outputPath}`);
