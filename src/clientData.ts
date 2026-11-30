import { ClientDataError } from "./errors.ts";
import { base64urlDecode } from "./encoding.ts";

export const CLIENT_DATA_CREATE = "webauthn.create";
export const CLIENT_DATA_GET = "webauthn.get";

export interface ParsedClientData {
  readonly type: string;
  readonly challenge: Uint8Array;
  readonly origin: string;
  readonly crossOrigin: boolean;
  readonly topOrigin: string | null;
  readonly raw: Uint8Array;
  readonly rawJson: string;
}

export function parseClientDataJSON(raw: Uint8Array): ParsedClientData {
  let text: string;
  try {
    text = new TextDecoder("utf-8", { fatal: true }).decode(raw);
  } catch (cause) {
    throw new ClientDataError("clientDataJSON is not valid UTF-8", { cause });
  }

  let json: unknown;
  try {
    json = JSON.parse(text);
  } catch (cause) {
    throw new ClientDataError("clientDataJSON is not valid JSON", { cause });
  }
  if (typeof json !== "object" || json === null || Array.isArray(json)) {
    throw new ClientDataError("clientDataJSON must be a JSON object");
  }

  const record = json as Record<string, unknown>;
  const type = requireString(record, "type");
  const challengeText = requireString(record, "challenge");
  const origin = requireString(record, "origin");

  let challenge: Uint8Array;
  try {
    challenge = base64urlDecode(challengeText);
  } catch (cause) {
    throw new ClientDataError("clientData challenge is not valid base64url", { cause });
  }

  let crossOrigin = false;
  if (record.crossOrigin !== undefined) {
    if (typeof record.crossOrigin !== "boolean") {
      throw new ClientDataError("clientData crossOrigin must be a boolean");
    }
    crossOrigin = record.crossOrigin;
  }

  let topOrigin: string | null = null;
  if (record.topOrigin !== undefined) {
    if (typeof record.topOrigin !== "string") {
      throw new ClientDataError("clientData topOrigin must be a string");
    }
    topOrigin = record.topOrigin;
  }

  return Object.freeze({
    type,
    challenge,
    origin,
    crossOrigin,
    topOrigin,
    raw,
    rawJson: text,
  });
}

function requireString(record: Record<string, unknown>, field: string): string {
  const value = record[field];
  if (typeof value !== "string") {
    throw new ClientDataError(`clientData ${field} must be a string`);
  }
  return value;
}
