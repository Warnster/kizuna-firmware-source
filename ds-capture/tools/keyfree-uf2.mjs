// Builds the published key-free UF2 from a KZ_ROM_TABLE build's DSpico.bin (linked at 0x101C0000): the boot stub in
// flash sector 0, then the firmware. See web/merge.js (keyfreeUf2) and firmware/src/kzRomTable.h.
//   node tools/keyfree-uf2.mjs <DSpico.bin> <out.uf2>
import { readFileSync, writeFileSync } from 'node:fs';
import { keyfreeUf2 } from '../web/merge.js';
const [bin, out] = process.argv.slice(2);
if (!out) { console.error('usage: node tools/keyfree-uf2.mjs <DSpico.bin> <out.uf2>'); process.exit(2); }
const u = keyfreeUf2(new Uint8Array(readFileSync(bin)));
writeFileSync(out, u);
console.log(`wrote ${out}: boot stub at 0x10000000 + firmware at 0x101C0000, ${u.length / 512} blocks`);
