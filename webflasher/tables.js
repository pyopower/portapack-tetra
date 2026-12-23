// SPDX-License-Identifier: GPL-3.0-or-later
// TETRA voice needs ETSI's speech codebooks, which are in no firmware of this project: the user downloads the archive
// from ETSI and this page copies its numbers into the room the firmware keeps for them, on this computer. Nothing is
// sent anywhere. The same rules as tools/tetra_tables.py; from M17Forge's flasher (tetratables.js, and zip.js, MIT,
// (c) 2026 The RadioFoundry Authors).
export const URL_ETSI = "https://www.etsi.org/deliver/etsi_en/300300_300399/30039502/01.03.03_60/en_30039502v010303p0.zip";
// the archives whose tables are known to be the right ones, V1.3.1 and V1.3.3 (both hold the same)
const KNOWN = ["1fe18c4773c8ccb52ef23ca5b4a0b0841b38d54ddd5d9c7d86eb8b060f132f39",
  "06fa7611fc92d46a2c0fb173aa3e007dc80a0c3f03b94eb8ed181c9b7e5f3034"];
const MAGIC = 0x54545443, VERSION = 1, HEAD = 16;
const TABLES = [["C-CODE/CLSP_334.TAB", "dico1_clsp", 256 * 3], ["C-CODE/CLSP_334.TAB", "dico2_clsp", 512 * 3],
  ["C-CODE/CLSP_334.TAB", "dico3_clsp", 512 * 4], ["C-CODE/ENER_QUA.TAB", "t_qua_ener", 64 * 2]];
export const BODY = 2 * TABLES.reduce((a, [, , n]) => a + n, 0);

const view = (b) => new DataView(b.buffer, b.byteOffset, b.byteLength);
export function crc32(b) {
  let c = 0xFFFFFFFF;
  for (const x of b) { c ^= x; for (let k = 0; k < 8; k++) c = (c >>> 1) ^ (0xEDB88320 & -(c & 1)); }
  return ~c >>> 0;
}
export async function sha256(b) {
  return Array.from(new Uint8Array(await crypto.subtle.digest("SHA-256", b))).map(x => x.toString(16).padStart(2, "0")).join("");
}

async function unzip(bytes, names) {
  const v = view(bytes), out = new Map();
  let e = bytes.length - 22;
  while (e >= 0 && v.getUint32(e, true) !== 0x06054B50) e--;
  if (e < 0) throw new Error("zip");
  let p = v.getUint32(e + 16, true);
  for (let i = v.getUint16(e + 10, true); i > 0; i--) {
    if (v.getUint32(p, true) !== 0x02014B50) throw new Error("zip");
    const nlen = v.getUint16(p + 28, true), name = new TextDecoder().decode(bytes.subarray(p + 46, p + 46 + nlen));
    if (names.includes(name)) {
      const l = v.getUint32(p + 42, true), at = l + 30 + v.getUint16(l + 26, true) + v.getUint16(l + 28, true);
      let data = bytes.subarray(at, at + v.getUint32(p + 20, true));
      if (v.getUint16(p + 10, true) === 8)
        data = new Uint8Array(await new Response(new Blob([data]).stream().pipeThrough(new DecompressionStream("deflate-raw"))).arrayBuffer());
      if (crc32(data) !== v.getUint32(p + 16, true)) throw new Error("zip: " + name);
      out.set(name, data);
    }
    p += 46 + nlen + v.getUint16(p + 30, true) + v.getUint16(p + 32, true);
  }
  return out;
}

// the numbers of `static Word16 name[...] = { ... };`, each a literal or a product of two ("16231 * 2")
function parse(text, name, count) {
  const m = new RegExp(`\\b${name}\\s*\\[[^\\]]*\\]\\s*=\\s*\\{([^}]*)\\}\\s*;`).exec(text.replace(/\/\*[\s\S]*?\*\//g, " "));
  const out = (m ? m[1].split(",") : []).map(e => e.trim()).filter(Boolean).map(e => {
    const p = /^(-?\d+)(?:\s*\*\s*(\d+))?$/.exec(e);
    return p ? Number(p[1]) * Number(p[2] || 1) : NaN;
  });
  if (out.length !== count || !out.every(x => x >= -32768 && x <= 32767)) throw new Error(name);
  return out;
}

// ETSI's .zip -> the block the firmware takes; null when it is not one of the known archives
export async function fromArchive(bytes) {
  if (!KNOWN.includes(await sha256(bytes))) return null;
  const files = await unzip(bytes, TABLES.map(x => x[0]));
  const block = new Uint8Array(HEAD + BODY), v = view(block);
  let at = HEAD;
  for (const [file, name, n] of TABLES)
    for (const x of parse(new TextDecoder("latin1").decode(files.get(file)), name, n)) { v.setInt16(at, x, true); at += 2; }
  [MAGIC, VERSION, BODY, crc32(block.subarray(HEAD))].forEach((x, i) => v.setUint32(4 * i, x, true));
  return block;
}

export const whole = (b) => b && b.length === HEAD + BODY && view(b).getUint32(0, true) === MAGIC && view(b).getUint32(4, true) === VERSION
  && view(b).getUint32(8, true) === BODY && view(b).getUint32(12, true) === crc32(b.subarray(HEAD));

// where a firmware keeps them: {at, filled}; null when it has no room (Mayhem, versions before v0.3.1)
export function room(image) {
  const v = view(image);
  for (let at = 0; at + HEAD + BODY <= image.length; at += 4) {
    if (v.getUint32(at, true) !== MAGIC || v.getUint32(at + 4, true) !== VERSION || v.getUint32(at + 8, true) !== BODY) continue;
    const b = image.subarray(at, at + HEAD + BODY);
    if (whole(b)) return { at, filled: true };
    if (b.subarray(HEAD).every(x => x === 0xFF)) return { at, filled: false };
  }
  return null;
}

// the firmware with the tables in, its last word again making all of them add up to 0 (Flash Utility checks it)
export function fill(image, block) {
  const r = room(image);
  if (!r || !whole(block)) throw new Error("tables");
  const out = image.slice(), v = view(out);
  out.set(block, r.at);
  let sum = 0;
  for (let i = 0; i < out.length - 4; i += 4) sum = (sum + v.getUint32(i, true)) >>> 0;
  v.setUint32(out.length - 4, -sum >>> 0, true);
  return out;
}
