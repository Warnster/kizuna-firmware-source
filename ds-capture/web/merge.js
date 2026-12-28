// Puts the owner's own ROMs into the published key-free capture firmware, entirely on their machine.
//
// The published image (firmware built with KZ_ROM_TABLE) holds no ROM and therefore no console keys. It finds the
// owner's ROMs in flash through a table (firmware/src/kzRomTable.h, docs/keyfree-dsi-layout.md, option A):
//
//   0x10000000  boot stub (in the published UF2)          0x101C0000  firmware (in the published UF2)
//   0x10001000  dsimode.nds (WRFU Tester v0.60)           0x101FF000  ROM table "KZROM2", written here
//   0x100FE000  default.nds (optional: DS and DS Lite)
//
// The DSpico's relocator (firmware/relocator) writes the same table for ROMs that are already in its flash; this is
// the route for a DSpico that has none, or for anyone who would rather upload their files.
// Works in a browser and in Node: no dependencies, inputs and output are Uint8Array.

export const STUB_ADDR = 0x10000000, STUB_LEN = 0x1000;
export const ROM_AREA = 0x10001000, ROM_AREA_END = 0x101c0000;
export const FW_ADDR = 0x101c0000, TABLE_ADDR = 0x101ff000, TABLE_LEN = 0x100;
export const DSI_ROM_ADDR = 0x10001000, DS_ROM_ADDR = 0x100fe000;
export const KIND_DS = 1, KIND_DSI = 2;
// The DSi ROM must be WRFU Tester v0.60: the WRFUxxed payload in the firmware only works with that version.
export const DSI_ROM_SIZE = 0xfc400, DSI_ROM_SHA1 = '2d65fb7a0c62a4f08954b98c95f42b804fccfd26';
export const MAX_DS_ROM = ROM_AREA_END - DS_ROM_ADDR;
const PAYLOAD = 256, BLOCK = 512;
const MAGIC0 = 0x0a324655, MAGIC1 = 0x9e5d5157, MAGIC_END = 0x0ab16f30;
const FAMILY_RP2040 = 0xe48bff56, FLAG_FAMILY = 0x2000;

function blocks(uf2) {
  if (uf2.length === 0 || uf2.length % BLOCK) throw new Error('Not a UF2 file (length is not a multiple of 512).');
  const v = new DataView(uf2.buffer, uf2.byteOffset, uf2.byteLength), out = [];
  for (let o = 0; o < uf2.length; o += BLOCK) {
    if (v.getUint32(o, true) !== MAGIC0 || v.getUint32(o + 4, true) !== MAGIC1 || v.getUint32(o + 508, true) !== MAGIC_END)
      throw new Error('Not a UF2 file (bad block marker).');
    out.push({ flags: v.getUint32(o + 8, true), addr: v.getUint32(o + 12, true), size: v.getUint32(o + 16, true),
               family: v.getUint32(o + 28, true), data: uf2.subarray(o + 32, o + 32 + v.getUint32(o + 16, true)) });
  }
  return out;
}

/** UF2 file from [{addr, data}] pieces of 256 bytes or less. */
export function uf2(pieces) {
  const out = new Uint8Array(pieces.length * BLOCK), v = new DataView(out.buffer);
  pieces.forEach((b, i) => {
    const o = i * BLOCK;
    v.setUint32(o, MAGIC0, true); v.setUint32(o + 4, MAGIC1, true); v.setUint32(o + 8, FLAG_FAMILY, true);
    v.setUint32(o + 12, b.addr, true); v.setUint32(o + 16, b.data.length, true);
    v.setUint32(o + 20, i, true); v.setUint32(o + 24, pieces.length, true); v.setUint32(o + 28, FAMILY_RP2040, true);
    out.set(b.data, o + 32);
    v.setUint32(o + 508, MAGIC_END, true);
  });
  return out;
}

function pages(addr, bytes) {
  const padded = new Uint8Array(Math.ceil(bytes.length / PAYLOAD) * PAYLOAD).fill(0xff);
  padded.set(bytes);
  const out = [];
  for (let o = 0; o < padded.length; o += PAYLOAD) out.push({ addr: addr + o, data: padded.subarray(o, o + PAYLOAD) });
  return out;
}

/** The published UF2 from the firmware image linked at FW_ADDR (DSpico.bin): the boot stub, then the firmware. */
export function keyfreeUf2(bin) {
  if (bin.length < 0x200 || bin.length > TABLE_ADDR - FW_ADDR) throw new Error(`Firmware image of ${bin.length} bytes does not fit below the table.`);
  const v = new DataView(bin.buffer, bin.byteOffset, bin.byteLength), reset = v.getUint32(0x104, true);
  // Boot2 runs whatever vector table it finds at 0x10000100; this one must send it into our firmware.
  if ((reset & ~1) < FW_ADDR || (reset & ~1) >= FW_ADDR + bin.length || !(reset & 1))
    throw new Error('The firmware image is not linked at 0x101C0000 (reset vector outside it).');
  // Stub: boot2 (256 bytes, runs from RAM, so it works anywhere) + the vector table and binary info header that follow
  // it, all pointing into the firmware at FW_ADDR. The rest of the sector is erased.
  const stub = new Uint8Array(STUB_LEN).fill(0xff);
  stub.set(bin.subarray(0, 0x200));
  return uf2([...pages(STUB_ADDR, stub), ...pages(FW_ADDR, bin)]);
}

function crc16(p, n) {
  let crc = 0xffff;
  for (let i = 0; i < n; i++) { crc ^= p[i]; for (let b = 0; b < 8; b++) crc = crc & 1 ? (crc >>> 1) ^ 0xa001 : crc >>> 1; }
  return crc;
}
export function crc32(p, n = p.length) {
  let crc = 0xffffffff;
  for (let i = 0; i < n; i++) { crc ^= p[i]; for (let b = 0; b < 8; b++) crc = crc & 1 ? (crc >>> 1) ^ 0xedb88320 : crc >>> 1; }
  return (~crc) >>> 0;
}

/** SHA-1 (FIPS 180-4), hex. Synchronous so merge() can stay synchronous in the browser. */
export function sha1(msg) {
  const ml = msg.length, len = ((ml + 8) >> 6) * 64 + 64, m = new Uint8Array(len);
  m.set(msg); m[ml] = 0x80;
  const dv = new DataView(m.buffer);
  dv.setUint32(len - 8, Math.floor(ml / 0x20000000), false); dv.setUint32(len - 4, (ml * 8) >>> 0, false);
  let [a0, b0, c0, d0, e0] = [0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476, 0xc3d2e1f0];
  const w = new Uint32Array(80), rol = (x, n) => (x << n) | (x >>> (32 - n));
  for (let o = 0; o < len; o += 64) {
    for (let i = 0; i < 16; i++) w[i] = dv.getUint32(o + i * 4, false);
    for (let i = 16; i < 80; i++) w[i] = rol(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
    let [a, b, c, d, e] = [a0, b0, c0, d0, e0];
    for (let i = 0; i < 80; i++) {
      const f = i < 20 ? (b & c) | (~b & d) : i < 40 ? b ^ c ^ d : i < 60 ? (b & c) | (b & d) | (c & d) : b ^ c ^ d;
      const k = i < 20 ? 0x5a827999 : i < 40 ? 0x6ed9eba1 : i < 60 ? 0x8f1bbcdc : 0xca62c1d6;
      const t = (rol(a, 5) + f + e + k + w[i]) >>> 0;
      e = d; d = c; c = rol(b, 30) >>> 0; b = a; a = t;
    }
    a0 = (a0 + a) >>> 0; b0 = (b0 + b) >>> 0; c0 = (c0 + c) >>> 0; d0 = (d0 + d) >>> 0; e0 = (e0 + e) >>> 0;
  }
  return [a0, b0, c0, d0, e0].map((x) => x.toString(16).padStart(8, '0')).join('');
}

/** Checks a file is a plausible DS ROM to boot from. name: for the message. */
export function checkRom(rom, name = 'default.nds') {
  if (rom.length < 0x8000) throw new Error(`${name} is too small to be a DS ROM.`);
  if ((rom[0x15c] | (rom[0x15d] << 8)) !== 0xcf56 || crc16(rom, 0x15e) !== (rom[0x15e] | (rom[0x15f] << 8)))
    throw new Error(`${name} does not have a valid DS header.`);
}

/** dsimode.nds must be WRFU Tester v0.60, byte for byte. */
export function checkDsiRom(rom) {
  checkRom(rom, 'dsimode.nds');
  if (rom.length !== DSI_ROM_SIZE || sha1(rom) !== DSI_ROM_SHA1)
    throw new Error('dsimode.nds is not WRFU Tester v0.60 (its SHA-1 is different): Kizuna capture on a DSi needs exactly that version.');
}

/** The 256-byte table page for [{kind, addr, size, rom}] (rom: at least its 0x160-byte header). */
export function tablePage(entries) {
  const t = new Uint8Array(TABLE_LEN).fill(0xff), v = new DataView(t.buffer);
  t.set(new TextEncoder().encode('KZROM2\0\0'), 0);
  v.setUint32(8, entries.length, true); v.setUint32(12, 0, true);
  entries.forEach((e, i) => {
    const o = 0x10 + i * 16;
    v.setUint32(o, e.kind, true); v.setUint32(o + 4, e.addr - 0x10000000, true); v.setUint32(o + 8, e.size, true);
    v.setUint32(o + 12, e.rom[0x15e] | (e.rom[0x15f] << 8), true);
  });
  v.setUint32(TABLE_LEN - 4, crc32(t, TABLE_LEN - 4), true);
  return t;
}

/**
 * firmware: the published key-free UF2. roms: { dsi: dsimode.nds (required), ds: default.nds (optional) }.
 * Returns the UF2 to flash. It holds the owner's ROMs, and so their console keys: never share it.
 */
export function merge(firmware, roms) {
  const { dsi, ds } = roms || {};
  if (!dsi) throw new Error('dsimode.nds is needed: Kizuna capture on a DSi starts from it.');
  checkDsiRom(dsi);
  if (ds) {
    checkRom(ds);
    if (ds.length > MAX_DS_ROM) throw new Error(`default.nds is ${ds.length} bytes: the most that fits is ${MAX_DS_ROM}.`);
  }
  const fw = blocks(firmware);
  let stub = false;
  for (const b of fw) {
    if (!(b.flags & FLAG_FAMILY) || b.family !== FAMILY_RP2040) throw new Error('The firmware file is not an RP2040 image.');
    const inStub = b.addr >= STUB_ADDR && b.addr + b.size <= STUB_ADDR + STUB_LEN;
    const inFw = b.addr >= FW_ADDR && b.addr + b.size <= TABLE_ADDR;
    if (!inStub && !inFw) throw new Error('The firmware file has data where the ROMs or the table go: is it the key-free capture image?');
    stub ||= inStub && b.addr === STUB_ADDR;
  }
  if (!stub) throw new Error('The firmware file has no boot stub: is it the key-free capture image?');
  const entries = [{ kind: KIND_DSI, addr: DSI_ROM_ADDR, size: dsi.length, rom: dsi }];
  if (ds) entries.push({ kind: KIND_DS, addr: DS_ROM_ADDR, size: ds.length, rom: ds });
  const all = fw.map((b) => ({ addr: b.addr, data: b.data }));
  for (const e of entries) all.push(...pages(e.addr, e.rom));
  all.push({ addr: TABLE_ADDR, data: tablePage(entries) });     // last block in the file
  return uf2(all);
}

/** The flash contents a UF2 would write, as {address -> byte} ranges: used by the tests. */
export function flashImage(file) {
  const bs = blocks(file), lo = Math.min(...bs.map((b) => b.addr)), hi = Math.max(...bs.map((b) => b.addr + b.size));
  const img = new Uint8Array(hi - lo).fill(0xff), written = new Uint8Array(hi - lo);
  for (const b of bs) { img.set(b.data, b.addr - lo); written.fill(1, b.addr - lo, b.addr - lo + b.size); }
  return { base: lo, img, written };
}
