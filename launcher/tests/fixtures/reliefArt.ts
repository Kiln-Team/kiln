// Synthetic art of the admin map's relief (admin-map-art.spec.ts, gpu-rest.spec.ts): flat pictures made here, no game art.
import { deflateSync, gzipSync } from "node:zlib";

const CRC = (() => {
  const t = new Int32Array(256);
  for (let n = 0; n < 256; n++) { let c = n; for (let k = 0; k < 8; k++) c = c & 1 ? 0xedb88320 ^ (c >>> 1) : c >>> 1; t[n] = c; }
  return t;
})();
function crc32(b: Buffer): number {
  let c = -1;
  for (const x of b) c = CRC[(c ^ x) & 0xff]! ^ (c >>> 8);
  return (c ^ -1) >>> 0;
}
function chunk(type: string, data: Buffer): Buffer {
  const head = Buffer.alloc(4);
  head.writeUInt32BE(data.length);
  const body = Buffer.concat([Buffer.from(type, "ascii"), data]);
  const crc = Buffer.alloc(4);
  crc.writeUInt32BE(crc32(body));
  return Buffer.concat([head, body, crc]);
}
/** A flat PNG (grey or RGB, 8 bits), `size` square: the relief's detail (1024², grey) and Shroud (512², RG) tiles. */
export function png(size: number, value: number[]): Buffer {
  const ch = value.length;
  const ihdr = Buffer.alloc(13);
  ihdr.writeUInt32BE(size, 0);
  ihdr.writeUInt32BE(size, 4);
  ihdr[8] = 8;
  ihdr[9] = ch === 1 ? 0 : 2;
  const row = Buffer.alloc(1 + size * ch);
  for (let i = 0; i < size; i++) for (let c = 0; c < ch; c++) row[1 + i * ch + c] = value[c]!;
  const raw = Buffer.concat(Array.from({ length: size }, () => row));
  return Buffer.concat([Buffer.from([0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a]), chunk("IHDR", ihdr), chunk("IDAT", deflateSync(raw)), chunk("IEND", Buffer.alloc(0))]);
}
export const DETAIL = png(1024, [128]);
export const FOG = png(512, [0, 0, 0]);
/** gpu/base.bin: the gzip of 1280² u16 heights (all at 1/4 of the range). */
export const BASE = gzipSync(Buffer.alloc(1280 * 1280 * 2, 0x40));
