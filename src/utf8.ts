import { ProtocolError } from './errors.ts';

const utf8Decoder = new TextDecoder('utf-8', { fatal: true });

export type Utf8ViolationCode =
  | 'invalid-utf8'
  | 'invalid-topic-name'
  | 'invalid-topic-filter';

export function validateUtf8(
  bytes: Uint8Array,
  start: number,
  end: number,
  baseOffset: number,
  field: string,
  code: Utf8ViolationCode = 'invalid-utf8',
): void {
  let index = start;
  while (index < end) {
    const first = bytes[index];
    if (first < 0x80) {
      index += 1;
      continue;
    }

    let sequenceLength: number;
    let minimumCodepoint: number;
    if (first >= 0xc2 && first <= 0xdf) {
      sequenceLength = 2;
      minimumCodepoint = 0x80;
    } else if (first >= 0xe0 && first <= 0xef) {
      sequenceLength = 3;
      minimumCodepoint = 0x800;
    } else if (first >= 0xf0 && first <= 0xf4) {
      sequenceLength = 4;
      minimumCodepoint = 0x10000;
    } else {
      throw new ProtocolError(
        `Non-canonical or invalid UTF-8 lead byte 0x${first.toString(16)}`,
        { offset: baseOffset + index, code, field },
      );
    }

    if (index + sequenceLength > end) {
      throw new ProtocolError(`Truncated UTF-8 sequence in ${field}`, {
        offset: baseOffset + end,
        code,
        field,
        expected: `${sequenceLength} bytes`,
        actual: end - index,
      });
    }

    let codepoint =
      first & (sequenceLength === 2 ? 0x1f : sequenceLength === 3 ? 0x0f : 0x07);
    for (let step = 1; step < sequenceLength; step += 1) {
      const continuation = bytes[index + step];
      if ((continuation & 0xc0) !== 0x80) {
        throw new ProtocolError('Invalid UTF-8 continuation byte', {
          offset: baseOffset + index + step,
          code,
          field,
        });
      }
      codepoint = (codepoint << 6) | (continuation & 0x3f);
    }

    const firstContinuation = bytes[index + 1];
    if (first === 0xe0 && firstContinuation < 0xa0) {
      throw new ProtocolError('Overlong UTF-8 encoding', {
        offset: baseOffset + index,
        code,
        field,
        actual: codepoint,
      });
    }
    if (first === 0xed && firstContinuation >= 0xa0) {
      throw new ProtocolError('UTF-8 encodes a UTF-16 surrogate', {
        offset: baseOffset + index,
        code,
        field,
        actual: codepoint,
      });
    }
    if (first === 0xf0 && firstContinuation < 0x90) {
      throw new ProtocolError('Overlong UTF-8 encoding', {
        offset: baseOffset + index,
        code,
        field,
        actual: codepoint,
      });
    }
    if (first === 0xf4 && firstContinuation > 0x8f) {
      throw new ProtocolError('UTF-8 codepoint exceeds U+10FFFF', {
        offset: baseOffset + index,
        code,
        field,
        actual: codepoint,
      });
    }
    if (codepoint < minimumCodepoint || codepoint > 0x10ffff) {
      throw new ProtocolError('Non-canonical UTF-8 encoding', {
        offset: baseOffset + index,
        code,
        field,
        actual: codepoint,
      });
    }

    index += sequenceLength;
  }
}

export function decodeUtf8(
  bytes: Uint8Array,
  start: number,
  end: number,
  baseOffset: number,
  field: string,
  code: Utf8ViolationCode = 'invalid-utf8',
): string {
  validateUtf8(bytes, start, end, baseOffset, field, code);
  return utf8Decoder.decode(bytes.subarray(start, end));
}

export function assertMqttTopicName(
  value: string,
  offset: number,
  allowEmpty = false,
): void {
  if (value.length === 0 && !allowEmpty) {
    throw new ProtocolError('Topic name must not be empty', {
      offset,
      code: 'invalid-topic-name',
      field: 'topicName',
    });
  }
  const nulIndex = value.indexOf('\u0000');
  if (nulIndex >= 0) {
    throw new ProtocolError('Topic name must not contain U+0000', {
      offset: offset + nulIndex,
      code: 'invalid-topic-name',
      field: 'topicName',
    });
  }
}
