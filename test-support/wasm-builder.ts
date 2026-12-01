import {
  encodeSignedLeb12832,
  encodeSignedLeb12864,
  encodeUnsignedLeb12832,
} from "../src/leb128.ts";

export const I32 = 0x7f;
export const I64 = 0x7e;
export const F32 = 0x7d;
export const F64 = 0x7c;

export function u32(value: number): number[] {
  return [...encodeUnsignedLeb12832(value)];
}

export function s32(value: number): number[] {
  return [...encodeSignedLeb12832(value)];
}

export function s64(value: bigint): number[] {
  return [...encodeSignedLeb12864(value)];
}

export function name(value: string): number[] {
  const encoded = [...new TextEncoder().encode(value)];
  return [...u32(encoded.length), ...encoded];
}

export function vec(items: readonly (readonly number[])[]): number[] {
  return [...u32(items.length), ...items.flat()];
}

export function section(id: number, payload: readonly number[]): number[] {
  return [id, ...u32(payload.length), ...payload];
}

export function moduleBytes(sections: readonly (readonly number[])[]): Uint8Array {
  return Uint8Array.from([
    0x00,
    0x61,
    0x73,
    0x6d,
    0x01,
    0x00,
    0x00,
    0x00,
    ...sections.flat(),
  ]);
}

export function functionType(
  params: readonly number[],
  results: readonly number[],
): number[] {
  return [0x60, ...u32(params.length), ...params, ...u32(results.length), ...results];
}

export function typeSection(types: readonly (readonly number[])[]): number[] {
  return section(1, vec(types));
}

export function importFunction(module: string, field: string, typeIndex: number): number[] {
  return [...name(module), ...name(field), 0x00, ...u32(typeIndex)];
}

export function importSection(imports: readonly (readonly number[])[]): number[] {
  return section(2, vec(imports));
}

export function functionSection(typeIndices: readonly number[]): number[] {
  return section(3, vec(typeIndices.map((index) => u32(index))));
}

export function tableSection(
  min: number,
  max: number | undefined,
): number[] {
  const limits = max === undefined ? [0x00, ...u32(min)] : [0x01, ...u32(min), ...u32(max)];
  return section(4, vec([[0x70, ...limits]]));
}

export function memorySection(min: number, max: number | undefined): number[] {
  const limits = max === undefined ? [0x00, ...u32(min)] : [0x01, ...u32(min), ...u32(max)];
  return section(5, vec([limits]));
}

export function exportFunction(field: string, functionIndex: number): number[] {
  return [...name(field), 0x00, ...u32(functionIndex)];
}

export function exportSection(exports: readonly (readonly number[])[]): number[] {
  return section(7, vec(exports));
}

export function elementSegment(
  tableIndex: number,
  offset: number,
  functionIndices: readonly number[],
): number[] {
  return [
    ...u32(tableIndex),
    0x41,
    ...s32(offset),
    0x0b,
    ...vec(functionIndices.map((index) => u32(index))),
  ];
}

export function elementSection(segments: readonly (readonly number[])[]): number[] {
  return section(9, vec(segments));
}

export function codeSection(bodies: readonly (readonly number[])[]): number[] {
  return section(
    10,
    vec(
      bodies.map((body) => {
        return [...u32(body.length), ...body];
      }),
    ),
  );
}

export function functionBody(
  localGroups: readonly (readonly [count: number, type: number])[],
  instructions: readonly number[],
): number[] {
  const locals = vec(localGroups.map(([count, type]) => [...u32(count), type]));
  return [...locals, ...instructions, 0x0b];
}

export function dataSegment(
  memoryIndex: number,
  offset: number,
  bytes: readonly number[],
): number[] {
  return [
    ...u32(memoryIndex),
    0x41,
    ...s32(offset),
    0x0b,
    ...u32(bytes.length),
    ...bytes,
  ];
}

export function dataSection(segments: readonly (readonly number[])[]): number[] {
  return section(11, vec(segments));
}
