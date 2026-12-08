export const MAX_BLOCK_DEPTH = 64;
export const MAX_STRING_BYTES = 64 * 1024;
export const MAX_TOKEN_BYTES = 64 * 1024;
export class ConfigParseError extends Error {
    code;
    byteOffset;
    line;
    column;
    range;
    precedingEvents = [];
    constructor(code, message, range, cause) {
        super(message, cause === undefined ? undefined : { cause });
        this.name = 'ConfigParseError';
        this.code = code;
        this.range = range;
        this.byteOffset = range.startByte;
        this.line = range.start.line;
        this.column = range.start.column;
    }
}
function isWhitespaceByte(byte) {
    return (byte === 0x20 ||
        byte === 0x09 ||
        byte === 0x0a ||
        byte === 0x0d ||
        byte === 0x0b ||
        byte === 0x0c);
}
function isLineBreakByte(byte) {
    return byte === 0x0a || byte === 0x0d;
}
function isHexDigit(byte) {
    return ((byte >= 0x30 && byte <= 0x39) ||
        (byte >= 0x41 && byte <= 0x46) ||
        (byte >= 0x61 && byte <= 0x66));
}
function isOctalDigit(byte) {
    return byte >= 0x30 && byte <= 0x37;
}
function utf8Width(firstByte) {
    if (firstByte >= 0xf0 && firstByte <= 0xf7)
        return 4;
    if (firstByte >= 0xe0 && firstByte <= 0xef)
        return 3;
    if (firstByte >= 0xc0 && firstByte <= 0xdf)
        return 2;
    return 1;
}
function utf8CodepointLength(codepoint) {
    if (codepoint <= 0x7f)
        return 1;
    if (codepoint <= 0x7ff)
        return 2;
    if (codepoint <= 0xffff)
        return 3;
    return 4;
}
function decodeUtf8Bytes(bytes) {
    let result = '';
    let index = 0;
    while (index < bytes.length) {
        const first = bytes[index];
        if (first < 0x80) {
            result += String.fromCharCode(first);
            index += 1;
            continue;
        }
        const width = utf8Width(first);
        if (width === 1 || index + width > bytes.length) {
            throw new Error('invalid UTF-8 sequence');
        }
        let codepoint;
        if (width === 2) {
            codepoint = first & 0x1f;
        }
        else if (width === 3) {
            codepoint = first & 0x0f;
        }
        else {
            codepoint = first & 0x07;
        }
        for (let offset = 1; offset < width; offset += 1) {
            const continuation = bytes[index + offset];
            if (continuation < 0x80 || continuation > 0xbf) {
                throw new Error('invalid UTF-8 continuation');
            }
            codepoint = (codepoint << 6) | (continuation & 0x3f);
        }
        if ((width === 2 && codepoint < 0x80) ||
            (width === 3 && codepoint < 0x800) ||
            (width === 4 && codepoint < 0x10000) ||
            codepoint > 0x10ffff ||
            (codepoint >= 0xd800 && codepoint <= 0xdfff)) {
            throw new Error('invalid UTF-8 codepoint');
        }
        result += width === 4 ? String.fromCodePoint(codepoint) : String.fromCharCode(codepoint);
        index += width;
    }
    return result;
}
class PositionTracker {
    offset = 0;
    line = 1;
    column = 1;
    charColumn = 1;
    utf16Column = 1;
    crPending = false;
    utf8Remaining = 0;
    utf8WidthValue = 1;
    snapshot() {
        return {
            byteOffset: this.offset,
            line: this.line,
            column: this.column,
            charColumn: this.charColumn,
            utf16Column: this.utf16Column,
        };
    }
    advance(byte) {
        this.offset += 1;
        if (byte === 0x0a) {
            if (!this.crPending)
                this.line += 1;
            this.resetColumns();
            this.crPending = false;
            this.utf8Remaining = 0;
            return;
        }
        if (byte === 0x0d) {
            this.line += 1;
            this.resetColumns();
            this.crPending = true;
            this.utf8Remaining = 0;
            return;
        }
        this.column += 1;
        if (this.utf8Remaining > 0) {
            this.utf8Remaining -= 1;
            if (this.utf8Remaining === 0) {
                this.charColumn += 1;
                this.utf16Column += this.utf8WidthValue === 4 ? 2 : 1;
            }
            return;
        }
        if (byte < 0x80) {
            this.charColumn += 1;
            this.utf16Column += 1;
        }
        else {
            this.utf8WidthValue = utf8Width(byte);
            this.utf8Remaining = this.utf8WidthValue - 1;
        }
        this.crPending = false;
    }
    reset() {
        this.offset = 0;
        this.line = 1;
        this.column = 1;
        this.charColumn = 1;
        this.utf16Column = 1;
        this.crPending = false;
        this.utf8Remaining = 0;
        this.utf8WidthValue = 1;
    }
    resetColumns() {
        this.column = 1;
        this.charColumn = 1;
        this.utf16Column = 1;
    }
}
class ByteBuffer {
    storage;
    maximumBytes;
    length = 0;
    constructor(maximumBytes) {
        this.maximumBytes = maximumBytes;
        this.storage = new Uint8Array(maximumBytes);
    }
    append(byte, current) {
        if (this.length >= this.maximumBytes) {
            throw new ConfigParseError('TOKEN_TOO_LARGE', `Staging buffer exceeds ${this.maximumBytes} bytes`, {
                startByte: current.byteOffset,
                endByte: current.byteOffset + 1,
                start: current,
                end: { ...current, byteOffset: current.byteOffset + 1, column: current.column + 1 },
            });
        }
        this.storage[this.length] = byte;
        this.length += 1;
    }
    reset() {
        this.length = 0;
    }
    bytes() {
        return this.storage.subarray(0, this.length);
    }
    decode() {
        return decodeUtf8Bytes(this.bytes());
    }
}
class Utf8StreamDecoder {
    pending = [];
    push(byte, current) {
        if (this.pending.length > 0) {
            this.pending.push(byte);
            const width = utf8Width(this.pending[0]);
            if (this.pending.length < width)
                return null;
            try {
                const decoded = decodeUtf8Bytes(new Uint8Array(this.pending));
                const codepoint = decoded.codePointAt(0) ?? byte;
                this.pending = [];
                return codepoint;
            }
            catch (cause) {
                throw new ConfigParseError('INVALID_UTF8', 'Invalid UTF-8 sequence in string literal', this.rangeFor(current), cause);
            }
        }
        if (byte < 0x80)
            return byte;
        const width = utf8Width(byte);
        if (width === 1) {
            throw new ConfigParseError('INVALID_UTF8', 'Invalid UTF-8 lead byte', this.rangeFor(current));
        }
        this.pending = [byte];
        return null;
    }
    flush(current) {
        if (this.pending.length > 0) {
            throw new ConfigParseError('INVALID_UTF8', 'Truncated UTF-8 sequence', this.rangeFor(current));
        }
    }
    reset() {
        this.pending = [];
    }
    rangeFor(current) {
        return {
            startByte: current.byteOffset,
            endByte: current.byteOffset + 1,
            start: current,
            end: { ...current, byteOffset: current.byteOffset + 1, column: current.column + 1 },
        };
    }
}
function createRootFrame() {
    return { block: null, openRange: null, depth: 0, ownerKey: null };
}
function canonicalListenerName(name) {
    const normalized = name.trim().toLowerCase().replace(/[_\s]+/g, '-').replace(/--+/g, '-');
    switch (normalized) {
        case 'field':
        case 'field-open':
        case 'field-start':
        case 'fieldstart':
        case 'field_start':
            return 'field-start';
        case 'scalar-value':
        case 'scalar':
        case 'value':
            return 'scalar';
        case 'string-value':
        case 'string-concat':
        case 'concatenated-string':
        case 'string':
            return 'string';
        case 'block-end':
        case 'block-close':
        case 'blockclose':
        case 'block_close':
        case 'close-block':
        case 'end-block':
            return 'block-close';
        case 'block-start':
        case 'block-open':
        case 'open-block':
            return 'block-open';
        case 'comment':
            return 'comment';
        case '*':
        case 'event':
        case 'data':
            return '*';
        default:
            return normalized;
    }
}
export class StreamingConfigParser {
    maxDepth;
    maxStringBytes;
    maxTokenBytes;
    emitComments;
    failed = null;
    get eventCount() {
        return this.eventSeq;
    }
    cursor = new PositionTracker();
    tokenBuffer;
    commentBuffer;
    utf8Decoder = new Utf8StreamDecoder();
    stack = [createRootFrame()];
    mode = 'expect';
    eventSeq = 0;
    batch = null;
    genericListeners = new Set();
    typedListeners = new Map();
    pendingField = null;
    keyStart = null;
    keyEnd = null;
    scalarStart = null;
    scalarEnd = null;
    scalarPurpose = 'value';
    stringPurpose = 'value';
    stringQuote = '"';
    stringStart = null;
    stringEnd = null;
    stringParts = [];
    stringUnits = 0;
    stringUtf8Bytes = 0;
    stringSegmentCount = 0;
    pendingHighSurrogate = null;
    escapeState = null;
    commentReturnMode = 'expect';
    commentStart = null;
    angleCandidate = null;
    angleCandidateGap = 0;
    constructor(options = {}) {
        const normalizedOptions = typeof options === 'function' ? { onEvent: options } : options;
        this.maxDepth = normalizedOptions.maxDepth ?? MAX_BLOCK_DEPTH;
        this.maxStringBytes = normalizedOptions.maxStringBytes ?? MAX_STRING_BYTES;
        this.maxTokenBytes = normalizedOptions.maxTokenBytes ?? MAX_TOKEN_BYTES;
        this.emitComments = normalizedOptions.emitComments ?? false;
        if (!Number.isInteger(this.maxDepth) ||
            this.maxDepth < 1 ||
            this.maxDepth > MAX_BLOCK_DEPTH) {
            throw new RangeError(`maxDepth must be an integer between 1 and ${MAX_BLOCK_DEPTH}`);
        }
        if (!Number.isSafeInteger(this.maxStringBytes) || this.maxStringBytes < 1) {
            throw new RangeError('maxStringBytes must be a positive integer');
        }
        if (!Number.isSafeInteger(this.maxTokenBytes) || this.maxTokenBytes < 1) {
            throw new RangeError('maxTokenBytes must be a positive integer');
        }
        this.tokenBuffer = new ByteBuffer(this.maxTokenBytes);
        this.commentBuffer = new ByteBuffer(this.maxTokenBytes);
        if (normalizedOptions.onEvent !== undefined) {
            this.onEvent(normalizedOptions.onEvent);
        }
    }
    onEvent(listener) {
        this.genericListeners.add(listener);
        return () => this.genericListeners.delete(listener);
    }
    on(typeOrListener, maybeListener) {
        if (typeof typeOrListener === 'function') {
            return this.onEvent(typeOrListener);
        }
        if (maybeListener === undefined) {
            throw new TypeError('An event listener is required');
        }
        const name = canonicalListenerName(typeOrListener);
        let listeners = this.typedListeners.get(name);
        if (listeners === undefined) {
            listeners = new Set();
            this.typedListeners.set(name, listeners);
        }
        listeners.add(maybeListener);
        return () => listeners?.delete(maybeListener);
    }
    addEventListener(type, listener) {
        return this.on(type, listener);
    }
    push(chunk) {
        if (this.failed !== null)
            throw this.failed;
        if (!(chunk instanceof Uint8Array)) {
            throw new TypeError('StreamingConfigParser.push expects a Uint8Array');
        }
        const batch = [];
        this.batch = batch;
        try {
            for (let index = 0; index < chunk.length; index += 1) {
                const byte = chunk[index];
                const start = this.cursor.snapshot();
                this.cursor.advance(byte);
                const end = this.cursor.snapshot();
                this.handleByte(byte, start, end);
            }
        }
        catch (error) {
            const parseError = this.toParseError(error, this.cursor.snapshot());
            parseError.precedingEvents = batch.slice();
            this.failed = parseError;
            throw parseError;
        }
        finally {
            this.batch = null;
        }
        return batch;
    }
    write(chunk) {
        return this.push(chunk);
    }
    feed(chunk) {
        return this.push(chunk);
    }
    end() {
        if (this.failed !== null)
            throw this.failed;
        const batch = [];
        this.batch = batch;
        try {
            this.finish();
        }
        catch (error) {
            const parseError = this.toParseError(error, this.cursor.snapshot());
            parseError.precedingEvents = batch.slice();
            this.failed = parseError;
            throw parseError;
        }
        finally {
            this.batch = null;
        }
        return batch;
    }
    reset() {
        this.cursor.reset();
        this.stack = [createRootFrame()];
        this.mode = 'expect';
        this.eventSeq = 0;
        this.failed = null;
        this.pendingField = null;
        this.keyStart = null;
        this.keyEnd = null;
        this.scalarStart = null;
        this.scalarEnd = null;
        this.stringParts = [];
        this.stringUnits = 0;
        this.stringUtf8Bytes = 0;
        this.stringSegmentCount = 0;
        this.pendingHighSurrogate = null;
        this.escapeState = null;
        this.angleCandidate = null;
        this.angleCandidateGap = 0;
        this.commentStart = null;
        this.tokenBuffer.reset();
        this.commentBuffer.reset();
        this.utf8Decoder.reset();
    }
    toParseError(error, current) {
        if (error instanceof ConfigParseError)
            return error;
        const range = this.rangeFrom(current, current);
        return new ConfigParseError('PARSE_FAILED', error instanceof Error ? error.message : String(error), range, error);
    }
    handleByte(byte, start, end) {
        switch (this.mode) {
            case 'expect':
                this.handleExpectByte(byte, start, end);
                break;
            case 'key':
                this.handleKeyByte(byte, start, end);
                break;
            case 'extension':
                this.handleExtensionByte(byte, start, end);
                break;
            case 'afterKey':
                this.handleAfterKeyByte(byte, start, end);
                break;
            case 'beforeValue':
                this.handleBeforeValueByte(byte, start, end);
                break;
            case 'scalar':
                this.handleScalarByte(byte, start, end);
                break;
            case 'string':
                this.handleStringByte(byte, start, end);
                break;
            case 'escape':
                this.handleEscapeByte(byte, start, end);
                break;
            case 'stringGap':
                this.handleStringGapByte(byte, start, end);
                break;
            case 'comment':
                this.handleCommentByte(byte, start);
                break;
            case 'angleCandidate':
                this.handleAngleCandidateByte(byte, start, end);
                break;
        }
    }
    handleExpectByte(byte, start, end) {
        if (isWhitespaceByte(byte))
            return;
        if (byte === 0x23) {
            this.enterComment('expect', start);
            return;
        }
        if (byte === 0x7d) {
            this.closeBlock('brace', start, end);
            return;
        }
        if (byte === 0x7b) {
            this.openBlock('brace', start, end);
            return;
        }
        if (byte === 0x3c) {
            this.openBlock('angle', start, end);
            return;
        }
        if (byte === 0x3e) {
            this.closeBlock('angle', start, end);
            return;
        }
        if (byte === 0x5b) {
            this.startExtensionKey(start, end);
            return;
        }
        if (byte === 0x22 || byte === 0x27) {
            this.startString('key', byte === 0x22 ? '"' : "'", start, end);
            return;
        }
        this.startKey(byte, start, end);
    }
    startKey(byte, start, end) {
        this.mode = 'key';
        this.pendingField = null;
        this.keyStart = start;
        this.keyEnd = end;
        this.tokenBuffer.reset();
        this.tokenBuffer.append(byte, start);
    }
    handleKeyByte(byte, start, end) {
        if (isWhitespaceByte(byte)) {
            this.completeKey();
            return;
        }
        if (byte === 0x3a || byte === 0x3d) {
            const separator = byte === 0x3a ? ':' : '=';
            this.completeKey();
            this.emitFieldStart(separator);
            this.mode = 'beforeValue';
            return;
        }
        if (byte === 0x7b || byte === 0x3c) {
            this.completeKey();
            this.openBlock(byte === 0x7b ? 'brace' : 'angle', start, end);
            return;
        }
        if (byte === 0x7d || byte === 0x3e) {
            this.completeKey();
            this.failAt('EXPECTED_VALUE', 'Field key is missing a value or block', this.rangeFrom(start, end));
        }
        if (byte === 0x23) {
            this.completeKey();
            this.enterComment('afterKey', start);
            return;
        }
        if (byte === 0x22 || byte === 0x27) {
            this.completeKey();
            this.emitFieldStart();
            this.startString('header', byte === 0x22 ? '"' : "'", start, end);
            return;
        }
        this.tokenBuffer.append(byte, start);
        this.keyEnd = end;
    }
    completeKey() {
        if (this.pendingField !== null && this.mode === 'afterKey')
            return this.pendingField;
        const keyStart = this.keyStart ?? this.cursor.snapshot();
        const keyEnd = this.keyEnd ?? keyStart;
        const range = this.rangeFrom(keyStart, keyEnd);
        const rawKey = this.tokenBuffer.decode();
        const extension = this.mode === 'extension';
        const key = extension ? rawKey.slice(1, -1) : rawKey;
        const field = {
            key,
            rawKey,
            keyRange: range,
            extension,
            separator: null,
            emitted: false,
        };
        this.pendingField = field;
        this.mode = 'afterKey';
        return field;
    }
    emitFieldStart(separator = this.pendingField?.separator ?? null) {
        const field = this.pendingField;
        if (field === null || field.emitted)
            return;
        field.separator = separator;
        field.emitted = true;
        this.emit({
            type: 'field-start',
            range: field.keyRange,
            key: field.key,
            rawKey: field.rawKey,
            extension: field.extension,
            keyRange: field.keyRange,
            separator: field.separator,
            depth: this.stack.length - 1,
            path: this.currentPath(),
        });
    }
    startExtensionKey(start, end) {
        this.mode = 'extension';
        this.pendingField = null;
        this.keyStart = start;
        this.keyEnd = end;
        this.tokenBuffer.reset();
        this.tokenBuffer.append(0x5b, start);
    }
    handleExtensionByte(byte, start, end) {
        if (byte === 0x5d) {
            this.tokenBuffer.append(byte, start);
            this.keyEnd = end;
            this.completeKey();
            return;
        }
        if (byte === 0x0a || byte === 0x0d) {
            this.failAt('INVALID_EXTENSION_KEY', 'Extension field key must not contain a line break before ]', this.rangeFrom(this.keyStart ?? start, end));
        }
        this.tokenBuffer.append(byte, start);
        this.keyEnd = end;
    }
    handleAfterKeyByte(byte, start, end) {
        if (isWhitespaceByte(byte))
            return;
        if (byte === 0x23) {
            this.enterComment('afterKey', start);
            return;
        }
        if (byte === 0x3a || byte === 0x3d) {
            if (this.pendingField !== null) {
                this.pendingField.separator = byte === 0x3a ? ':' : '=';
            }
            this.emitFieldStart(byte === 0x3a ? ':' : '=');
            this.mode = 'beforeValue';
            return;
        }
        if (byte === 0x7b || byte === 0x3c) {
            this.openBlock(byte === 0x7b ? 'brace' : 'angle', start, end);
            return;
        }
        if (byte === 0x7d || byte === 0x3e) {
            this.failAt('EXPECTED_VALUE', 'Field key is missing a value or block', this.rangeFrom(start, end));
        }
        if (byte === 0x22 || byte === 0x27) {
            this.emitFieldStart();
            this.startString('header', byte === 0x22 ? '"' : "'", start, end);
            return;
        }
        this.emitFieldStart();
        this.startScalar('header', byte, start, end);
    }
    handleBeforeValueByte(byte, start, end) {
        if (isWhitespaceByte(byte))
            return;
        if (byte === 0x23) {
            this.enterComment('beforeValue', start);
            return;
        }
        if (byte === 0x22 || byte === 0x27) {
            this.emitFieldStart();
            this.startString('value', byte === 0x22 ? '"' : "'", start, end);
            return;
        }
        if (byte === 0x7b || byte === 0x3c) {
            this.openBlock(byte === 0x7b ? 'brace' : 'angle', start, end);
            return;
        }
        if (byte === 0x7d || byte === 0x3e) {
            this.failAt('EXPECTED_VALUE', 'Expected a field value before block close', this.rangeFrom(start, end));
        }
        this.emitFieldStart();
        this.startScalar('value', byte, start, end);
    }
    startScalar(purpose, byte, start, end) {
        this.mode = 'scalar';
        this.scalarPurpose = purpose;
        this.scalarStart = start;
        this.scalarEnd = end;
        this.tokenBuffer.reset();
        this.tokenBuffer.append(byte, start);
    }
    handleScalarByte(byte, start, end) {
        if (this.scalarPurpose === 'header') {
            if (isWhitespaceByte(byte)) {
                this.finalizeScalar();
                this.mode = 'afterKey';
                return;
            }
            if (byte === 0x23) {
                this.finalizeScalar();
                this.enterComment('afterKey', start);
                return;
            }
            if (byte === 0x2c || byte === 0x3b) {
                this.finalizeScalar();
                this.mode = 'afterKey';
                return;
            }
            if (byte === 0x7d) {
                this.finalizeScalar();
                this.closeBlock('brace', start, end);
                return;
            }
            if (byte === 0x3e && this.stack[this.stack.length - 1]?.block === 'angle') {
                this.angleCandidate = { start, end };
                this.angleCandidateGap = 0;
                this.mode = 'angleCandidate';
                return;
            }
            this.tokenBuffer.append(byte, start);
            this.scalarEnd = end;
            return;
        }
        if (isLineBreakByte(byte)) {
            this.finalizeScalar();
            this.mode = 'expect';
            return;
        }
        if (isWhitespaceByte(byte)) {
            this.tokenBuffer.append(byte, start);
            return;
        }
        if (byte === 0x23) {
            this.finalizeScalar();
            this.enterComment('expect', start);
            return;
        }
        if (byte === 0x2c || byte === 0x3b) {
            this.finalizeScalar();
            this.mode = 'expect';
            return;
        }
        if (byte === 0x7d) {
            this.finalizeScalar();
            this.closeBlock('brace', start, end);
            return;
        }
        if (byte === 0x3e && this.stack[this.stack.length - 1]?.block === 'angle') {
            this.angleCandidate = { start, end };
            this.angleCandidateGap = 0;
            this.mode = 'angleCandidate';
            return;
        }
        this.tokenBuffer.append(byte, start);
        this.scalarEnd = end;
    }
    finalizeScalar() {
        if (this.scalarStart === null || this.scalarEnd === null)
            return;
        const range = this.rangeFrom(this.scalarStart, this.scalarEnd);
        const raw = this.tokenBuffer.decode().trim();
        const parsed = parseScalarToken(raw);
        this.emit({
            type: 'scalar',
            range,
            value: parsed.value,
            raw,
            scalarType: parsed.scalarType,
            depth: this.stack.length - 1,
            path: this.currentPath(),
        });
        this.tokenBuffer.reset();
        this.scalarStart = null;
        this.scalarEnd = null;
        if (this.scalarPurpose === 'value')
            this.pendingField = null;
    }
    handleAngleCandidateByte(byte, start, end) {
        const candidate = this.angleCandidate;
        if (candidate === null) {
            this.mode = 'scalar';
            this.handleScalarByte(byte, start, end);
            return;
        }
        if (byte === 0x20 || byte === 0x09 || byte === 0x0b || byte === 0x0c) {
            this.angleCandidateGap += 1;
            return;
        }
        if (isLineBreakByte(byte) || byte === 0x23 || byte === 0x2c || byte === 0x3b || byte === 0x7d) {
            this.finalizeScalar();
            this.angleCandidate = null;
            this.angleCandidateGap = 0;
            this.closeBlock('angle', candidate.start, candidate.end);
            this.mode = 'expect';
            if (byte === 0x23)
                this.enterComment('expect', start);
            else if (byte === 0x2c || byte === 0x3b)
                this.mode = 'expect';
            else if (byte === 0x7d)
                this.closeBlock('brace', start, end);
            else
                this.handleExpectByte(byte, start, end);
            return;
        }
        this.angleCandidate = null;
        const gapCount = this.angleCandidateGap;
        this.angleCandidateGap = 0;
        this.mode = 'scalar';
        this.tokenBuffer.append(0x3e, candidate.start);
        for (let gapIndex = 0; gapIndex < gapCount; gapIndex += 1) {
            this.tokenBuffer.append(0x20, candidate.start);
        }
        this.scalarEnd = candidate.end;
        this.handleScalarByte(byte, start, end);
    }
    startString(purpose, quote, start, end) {
        this.mode = 'string';
        this.stringPurpose = purpose;
        this.stringQuote = quote;
        this.stringStart = start;
        this.stringEnd = end;
        this.stringParts = [];
        this.stringUnits = 0;
        this.stringUtf8Bytes = 0;
        this.stringSegmentCount = 1;
        this.pendingHighSurrogate = null;
        this.escapeState = null;
        this.utf8Decoder.reset();
    }
    handleStringByte(byte, start, end) {
        if (byte === this.stringQuote.charCodeAt(0)) {
            this.stringEnd = end;
            this.escapeState = null;
            this.mode = 'stringGap';
            return;
        }
        if (byte === 0x5c) {
            this.escapeState = { kind: 'pending', digits: '', start };
            this.mode = 'escape';
            return;
        }
        if (byte === 0x0a || byte === 0x0d) {
            this.failAt('UNCLOSED_STRING', 'String literal contains an unescaped line break', this.rangeFrom(this.stringStart ?? start, start));
        }
        const codepoint = this.utf8Decoder.push(byte, start);
        if (codepoint !== null) {
            this.flushPendingHighSurrogate(start);
            this.appendStringCodepoint(codepoint, start);
        }
        this.stringEnd = end;
    }
    handleEscapeByte(byte, start, end) {
        const escape = this.escapeState;
        if (escape === null) {
            this.mode = 'string';
            this.handleStringByte(byte, start, end);
            return;
        }
        if (escape.kind === 'pending') {
            if (isOctalDigit(byte)) {
                escape.kind = 'octal';
                escape.digits = String.fromCharCode(byte);
                return;
            }
            if (byte === 0x78) {
                escape.kind = 'hex';
                escape.digits = '';
                return;
            }
            if (byte === 0x75) {
                escape.kind = 'unicode';
                escape.digits = '';
                return;
            }
            if (byte === 0x0d) {
                escape.kind = 'crContinuation';
                return;
            }
            if (byte === 0x0a) {
                this.finishEscapeToString();
                return;
            }
            const simple = simpleEscapeValue(byte);
            if (simple !== undefined) {
                this.appendStringCodepoint(simple, start);
                this.finishEscapeToString();
                return;
            }
            this.failAt('INVALID_ESCAPE', `Unsupported string escape \\${String.fromCharCode(byte)}`, this.rangeFrom(escape.start, end));
        }
        if (escape.kind === 'octal') {
            if (isOctalDigit(byte) && escape.digits.length < 3) {
                escape.digits += String.fromCharCode(byte);
                if (escape.digits.length === 3) {
                    this.completeOctalEscape(escape, start);
                    this.finishEscapeToString();
                }
                return;
            }
            this.completeOctalEscape(escape, start);
            this.finishEscapeToString();
            this.handleStringByte(byte, start, end);
            return;
        }
        if (escape.kind === 'hex') {
            if (isHexDigit(byte) && escape.digits.length < 2) {
                escape.digits += String.fromCharCode(byte);
                if (escape.digits.length === 2) {
                    this.appendStringCodepoint(Number.parseInt(escape.digits, 16), start);
                    this.finishEscapeToString();
                }
                return;
            }
            if (escape.digits.length === 0) {
                this.failAt('INVALID_HEX_ESCAPE', 'Hexadecimal escape requires hex digits', this.rangeFrom(escape.start, end));
            }
            this.appendStringCodepoint(Number.parseInt(escape.digits, 16), start);
            this.finishEscapeToString();
            this.handleStringByte(byte, start, end);
            return;
        }
        if (escape.kind === 'unicode') {
            if (isHexDigit(byte) && escape.digits.length < 4) {
                escape.digits += String.fromCharCode(byte);
                if (escape.digits.length === 4) {
                    this.appendUtf16CodeUnit(Number.parseInt(escape.digits, 16), start);
                    this.finishEscapeToString();
                }
                return;
            }
            this.failAt('INVALID_UNICODE_ESCAPE', 'Unicode escape requires exactly four hexadecimal digits', this.rangeFrom(escape.start, end));
        }
        if (escape.kind === 'crContinuation') {
            if (byte === 0x0a) {
                this.finishEscapeToString();
                return;
            }
            this.finishEscapeToString();
            this.handleStringByte(byte, start, end);
        }
    }
    finishEscapeToString() {
        this.escapeState = null;
        this.mode = 'string';
    }
    completeOctalEscape(escape, current) {
        const value = Number.parseInt(escape.digits, 8);
        if (value > 0o377) {
            this.failAt('INVALID_OCTAL_ESCAPE', `Octal escape ${escape.digits} is outside byte range`, this.rangeFrom(escape.start, current));
        }
        this.appendStringCodepoint(value, current);
    }
    appendUtf16CodeUnit(unit, current) {
        if (unit >= 0xd800 && unit <= 0xdbff) {
            this.flushPendingHighSurrogate(current);
            this.pendingHighSurrogate = unit;
            return;
        }
        if (unit >= 0xdc00 && unit <= 0xdfff && this.pendingHighSurrogate !== null) {
            const high = this.pendingHighSurrogate;
            this.pendingHighSurrogate = null;
            const codepoint = 0x10000 + ((high - 0xd800) << 10) + (unit - 0xdc00);
            this.appendStringCodepoint(codepoint, current);
            return;
        }
        if (this.pendingHighSurrogate !== null) {
            this.flushPendingHighSurrogate(current);
            this.pendingHighSurrogate = null;
        }
        this.appendStringCodepoint(unit, current);
    }
    flushPendingHighSurrogate(current) {
        if (this.pendingHighSurrogate === null)
            return;
        const highSurrogate = this.pendingHighSurrogate;
        this.pendingHighSurrogate = null;
        this.appendStringCodepoint(highSurrogate, current);
    }
    appendStringCodepoint(codepoint, current) {
        const addedUnits = codepoint > 0xffff ? 2 : 1;
        const addedBytes = utf8CodepointLength(codepoint);
        if (this.stringUnits + addedUnits > this.maxStringBytes || this.stringUtf8Bytes + addedBytes > this.maxStringBytes) {
            const offendingEnd = {
                ...current,
                byteOffset: current.byteOffset + 1,
                column: current.column + 1,
            };
            this.failAt('STRING_TOO_LARGE', `String staging exceeds ${this.maxStringBytes} bytes`, this.rangeFrom(current, offendingEnd));
        }
        this.stringParts.push(codepoint > 0xffff ? String.fromCodePoint(codepoint) : String.fromCharCode(codepoint));
        this.stringUnits += addedUnits;
        this.stringUtf8Bytes += addedBytes;
    }
    handleStringGapByte(byte, start, end) {
        if (isWhitespaceByte(byte))
            return;
        if (byte === 0x23) {
            this.enterComment('stringGap', start);
            return;
        }
        if (byte === 0x22 || byte === 0x27) {
            this.stringSegmentCount += 1;
            this.continueStringSegment(byte === 0x22 ? '"' : "'", end);
            return;
        }
        const completed = this.buildStringResult();
        if (this.stringPurpose === 'value') {
            this.emitStringValue(completed);
            this.pendingField = null;
            this.mode = 'expect';
            this.handleExpectByte(byte, start, end);
        }
        else if (this.stringPurpose === 'header') {
            this.emitStringValue(completed);
            this.mode = 'afterKey';
            this.handleAfterKeyByte(byte, start, end);
        }
        else {
            this.pendingField = {
                key: completed.value,
                rawKey: completed.value,
                keyRange: completed.range,
                extension: false,
                separator: null,
                emitted: false,
            };
            this.mode = 'afterKey';
            if (byte === 0x3a || byte === 0x3d) {
                this.pendingField.separator = byte === 0x3a ? ':' : '=';
                this.emitFieldStart(byte === 0x3a ? ':' : '=');
            }
            else {
                this.emitFieldStart();
            }
            this.handleAfterKeyByte(byte, start, end);
        }
    }
    continueStringSegment(quote, end) {
        this.mode = 'string';
        this.stringQuote = quote;
        this.stringEnd = end;
        this.escapeState = null;
        this.utf8Decoder.reset();
    }
    buildStringResult() {
        if (this.pendingHighSurrogate !== null) {
            this.flushPendingHighSurrogate(this.stringEnd ?? this.cursor.snapshot());
        }
        const start = this.stringStart ?? this.cursor.snapshot();
        const end = this.stringEnd ?? start;
        const range = this.rangeFrom(start, end);
        const result = {
            value: this.stringParts.join(''),
            range,
            segmentCount: this.stringSegmentCount,
            utf8ByteLength: this.stringUtf8Bytes,
            quote: this.stringQuote,
        };
        this.stringParts = [];
        this.stringUnits = 0;
        this.stringUtf8Bytes = 0;
        this.stringSegmentCount = 0;
        this.escapeState = null;
        this.utf8Decoder.reset();
        return result;
    }
    emitStringValue(result) {
        this.emit({
            type: 'string',
            range: result.range,
            value: result.value,
            segmentCount: result.segmentCount,
            quote: result.quote,
            utf8ByteLength: result.utf8ByteLength,
            depth: this.stack.length - 1,
            path: this.currentPath(),
        });
    }
    enterComment(returnMode, start) {
        this.mode = 'comment';
        this.commentReturnMode = returnMode;
        this.commentStart = start;
        this.commentBuffer.reset();
    }
    handleCommentByte(byte, start) {
        if (byte === 0x0a || byte === 0x0d) {
            this.completeComment(start);
            this.mode = this.commentReturnMode;
            return;
        }
        if (this.emitComments) {
            this.commentBuffer.append(byte, start);
        }
    }
    completeComment(end) {
        const start = this.commentStart ?? end;
        const range = this.rangeFrom(start, end);
        if (this.emitComments) {
            this.emit({
                type: 'comment',
                range,
                text: this.commentBuffer.decode(),
                depth: this.stack.length - 1,
                path: this.currentPath(),
            });
        }
        this.commentBuffer.reset();
        this.commentStart = null;
    }
    finish() {
        if (this.mode === 'comment') {
            this.completeComment(this.cursor.snapshot());
            this.mode = this.commentReturnMode;
        }
        if (this.mode === 'escape') {
            const escape = this.escapeState;
            if (escape !== null) {
                if (escape.kind === 'octal' && escape.digits.length > 0) {
                    this.completeOctalEscape(escape, this.cursor.snapshot());
                }
                else if (escape.kind === 'hex' && escape.digits.length > 0) {
                    this.appendStringCodepoint(Number.parseInt(escape.digits, 16), this.cursor.snapshot());
                }
                else if (escape.kind === 'unicode') {
                    this.failAt('INVALID_UNICODE_ESCAPE', 'Unicode escape is truncated at end of input', this.rangeFrom(escape.start, this.cursor.snapshot()));
                }
            }
        }
        if (this.mode === 'string' || this.mode === 'escape') {
            this.failAt('UNCLOSED_STRING', 'String literal is not closed before end of input', this.rangeFrom(this.stringStart ?? this.cursor.snapshot(), this.cursor.snapshot()));
        }
        if (this.mode === 'stringGap') {
            const completed = this.buildStringResult();
            if (this.stringPurpose === 'value') {
                this.emitStringValue(completed);
                this.pendingField = null;
                this.mode = 'expect';
            }
            else if (this.stringPurpose === 'header') {
                this.emitStringValue(completed);
                this.mode = 'afterKey';
            }
            else {
                this.pendingField = {
                    key: completed.value,
                    rawKey: completed.value,
                    keyRange: completed.range,
                    extension: false,
                    separator: null,
                    emitted: true,
                };
                this.mode = 'afterKey';
            }
        }
        if (this.mode === 'scalar') {
            this.finalizeScalar();
            this.mode = this.scalarPurpose === 'header' ? 'afterKey' : 'expect';
        }
        if (this.mode === 'angleCandidate' && this.angleCandidate !== null) {
            const candidate = this.angleCandidate;
            this.finalizeScalar();
            this.angleCandidate = null;
            this.angleCandidateGap = 0;
            this.closeBlock('angle', candidate.start, candidate.end);
            this.mode = 'expect';
        }
        if (this.mode === 'key' || this.mode === 'extension') {
            this.completeKey();
            this.failAt('EXPECTED_VALUE', 'Field key is not followed by a value or block before end of input', this.rangeFrom(this.keyStart ?? this.cursor.snapshot(), this.cursor.snapshot()));
        }
        if (this.mode === 'beforeValue') {
            this.failAt('EXPECTED_VALUE', 'Field value is missing before end of input', this.rangeFrom(this.pendingField?.keyRange.start ?? this.cursor.snapshot(), this.cursor.snapshot()));
        }
        if (this.mode === 'afterKey' && this.pendingField !== null) {
            this.failAt('EXPECTED_VALUE', 'Field key is missing a value or block before end of input', this.rangeFrom(this.pendingField.keyRange.start, this.cursor.snapshot()));
        }
        const top = this.stack[this.stack.length - 1];
        if (top !== undefined && top.block !== null && top.openRange !== null) {
            this.failAt('UNCLOSED_BLOCK', `Unclosed ${top.block} block at depth ${top.depth}`, this.rangeFrom(top.openRange.start, this.cursor.snapshot()));
        }
    }
    openBlock(kind, start, end) {
        const newDepth = this.stack.length;
        if (newDepth > this.maxDepth) {
            this.failAt('MAX_DEPTH_EXCEEDED', `Block nesting depth exceeds ${this.maxDepth}`, this.rangeFrom(start, end));
        }
        this.emitFieldStart();
        const path = this.currentPath();
        const range = this.rangeFrom(start, end);
        const ownerKey = this.pendingField?.key ?? null;
        this.stack.push({ block: kind, openRange: range, depth: newDepth, ownerKey });
        this.emit({
            type: 'block-open',
            range,
            block: kind,
            depth: newDepth,
            ownerKey,
            path,
        });
        this.pendingField = null;
        this.mode = 'expect';
        this.tokenBuffer.reset();
        this.scalarStart = null;
        this.scalarEnd = null;
        this.angleCandidate = null;
    }
    closeBlock(kind, start, end) {
        const top = this.stack[this.stack.length - 1];
        if (top === undefined || top.block === null) {
            this.failAt('UNMATCHED_CLOSER', `Unexpected ${kind === 'brace' ? '}' : '>'} without an open block`, this.rangeFrom(start, end));
        }
        if (top.block !== kind) {
            this.failAt('UNMATCHED_CLOSER', `Expected ${top.block === 'brace' ? '}' : '>'} but found ${kind === 'brace' ? '}' : '>'}`, this.rangeFrom(start, end));
        }
        const closeRange = this.rangeFrom(start, end);
        const blockRange = this.rangeFrom(top.openRange?.start ?? start, end);
        this.emit({
            type: 'block-close',
            range: closeRange,
            block: kind,
            depth: top.depth,
            ownerKey: top.ownerKey,
            blockRange,
            path: this.currentPath(),
        });
        this.stack.pop();
        this.mode = 'expect';
        this.pendingField = null;
        this.tokenBuffer.reset();
        this.scalarStart = null;
        this.scalarEnd = null;
        this.angleCandidate = null;
    }
    currentPath() {
        const path = [];
        for (const frame of this.stack.slice(1)) {
            if (frame.ownerKey !== null)
                path.push(frame.ownerKey);
        }
        if (this.pendingField !== null)
            path.push(this.pendingField.key);
        return path;
    }
    rangeFrom(start, end) {
        return { startByte: start.byteOffset, endByte: end.byteOffset, start, end };
    }
    failAt(code, message, range) {
        throw new ConfigParseError(code, message, range);
    }
    emit(event) {
        const range = event.range;
        const full = {
            ...event,
            seq: (this.eventSeq += 1),
            kind: event.type,
            event: event.type,
            eventName: event.type,
            eventType: event.type,
            byteRange: [range.startByte, range.endByte],
            startByte: range.startByte,
            endByte: range.endByte,
            line: range.start.line,
            column: range.start.column,
            endLine: range.end.line,
            endColumn: range.end.column,
        };
        Object.freeze(full.range.start);
        Object.freeze(full.range.end);
        Object.freeze(full.range);
        Object.freeze(full.byteRange);
        Object.freeze(full);
        const emitted = full;
        this.batch?.push(emitted);
        for (const listener of this.genericListeners)
            listener(emitted);
        const typed = this.typedListeners.get(event.type);
        if (typed !== undefined) {
            for (const listener of typed)
                listener(emitted);
        }
        return emitted;
    }
}
function simpleEscapeValue(byte) {
    switch (byte) {
        case 0x61:
            return 0x07;
        case 0x62:
            return 0x08;
        case 0x66:
            return 0x0c;
        case 0x6e:
            return 0x0a;
        case 0x72:
            return 0x0d;
        case 0x74:
            return 0x09;
        case 0x76:
            return 0x0b;
        case 0x5c:
            return 0x5c;
        case 0x22:
            return 0x22;
        case 0x27:
            return 0x27;
        case 0x2f:
            return 0x2f;
        case 0x3f:
            return 0x3f;
        default:
            return undefined;
    }
}
function parseScalarToken(raw) {
    if (raw === 'true')
        return { value: true, scalarType: 'boolean' };
    if (raw === 'false')
        return { value: false, scalarType: 'boolean' };
    if (raw === 'null' || raw === '~')
        return { value: null, scalarType: 'null' };
    if (/^[+-]?0[xX][0-9a-fA-F]+$/.test(raw)) {
        return { value: Number(raw), scalarType: 'hex-number' };
    }
    if (/^[+-]?0[oO][0-7]+$/.test(raw)) {
        return { value: Number(raw), scalarType: 'octal-number' };
    }
    if (/^[+-]?0[bB][01]+$/.test(raw)) {
        return { value: Number(raw), scalarType: 'binary-number' };
    }
    if (/^[+-]?(?:\d+(?:\.\d*)?|\.\d+)(?:[eE][+-]?\d+)?$/.test(raw)) {
        return { value: Number(raw), scalarType: 'number' };
    }
    if (raw === 'NaN')
        return { value: Number.NaN, scalarType: 'number' };
    if (raw === 'Infinity' || raw === '-Infinity')
        return { value: Number(raw), scalarType: 'number' };
    return { value: raw, scalarType: 'literal' };
}
export function parseConfig(input, options = {}) {
    const bytes = typeof input === 'string' ? new TextEncoder().encode(input) : input;
    const parser = new StreamingConfigParser(options);
    const events = [...parser.push(bytes), ...parser.end()];
    return { events, parser };
}
export async function* parseEventStream(chunks, options = {}) {
    const parser = new StreamingConfigParser(options);
    for await (const chunk of chunks) {
        yield* parser.push(chunk);
    }
    yield* parser.end();
}
export const StreamingConfigStateMachine = StreamingConfigParser;
export const ConfigStreamParser = StreamingConfigParser;
export const createStreamingConfigParser = (options) => new StreamingConfigParser(options);
export const createStreamingParser = createStreamingConfigParser;
export const StreamingStateMachine = StreamingConfigParser;
export const parseStreamingConfig = parseConfig;
export const streamConfigEvents = parseEventStream;
export default StreamingConfigParser;
