export interface ContentTypeParameters {
  readonly mediaType: string;
  readonly boundary?: string;
}

function splitParameters(value: string): string[] {
  const parts: string[] = [];
  let current = '';
  let inQuotes = false;
  let escaped = false;

  for (let index = 0; index < value.length; index += 1) {
    const char = value[index];
    if (escaped) {
      current += char;
      escaped = false;
      continue;
    }
    if (char === '\\' && inQuotes) {
      escaped = true;
      continue;
    }
    if (char === '"') {
      inQuotes = !inQuotes;
      current += char;
      continue;
    }
    if (char === ';' && !inQuotes) {
      parts.push(current);
      current = '';
      continue;
    }
    current += char;
  }
  parts.push(current);
  return parts;
}

function unquoteParameter(value: string): string {
  const trimmed = value.trim();
  if (
    trimmed.length >= 2 &&
    trimmed.startsWith('"') &&
    trimmed.endsWith('"')
  ) {
    return trimmed
      .slice(1, -1)
      .replace(/\\(.)/g, (_match, character: string) => character);
  }
  return trimmed;
}

export function parseContentType(value: string): ContentTypeParameters {
  const parts = splitParameters(value);
  const mediaType = (parts[0] ?? '').trim().toLowerCase();
  const result: ContentTypeParameters = { mediaType };

  for (const part of parts.slice(1)) {
    const equals = part.indexOf('=');
    if (equals === -1) continue;
    const name = part.slice(0, equals).trim().toLowerCase();
    const parameterValue = unquoteParameter(part.slice(equals + 1));
    if (name === 'boundary' && parameterValue.length > 0) {
      return { mediaType, boundary: parameterValue };
    }
  }

  return result;
}

export function extractMultipartBoundary(
  headers: readonly { name: string; value: string }[],
): string | null {
  const contentType = headers.find(
    (header) => header.name.toLowerCase() === 'content-type',
  );
  if (!contentType) return null;

  const parsed = parseContentType(contentType.value);
  if (!parsed.mediaType.startsWith('multipart/')) return null;
  return parsed.boundary ?? null;
}
