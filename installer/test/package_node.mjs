// Runs the page's identification and packaging code in Node on a synthetic
// game (a fake default.xbe and a few small files, no game data), writes the
// zips to a temporary folder and checks them with Python's zipfile.
// Usage: node test/package_node.mjs [path to a real default.xbe, to check its
// title ID and whether the manifest knows it]
// Adapted from defjam-sw-installer (R-drg), itself from the-simpsons-game-nx-installer.
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import { execFileSync } from 'node:child_process';
import { createPackage, identifyGame, readTitleId, rootAtExecutable, sha256, TITLE_ID } from '../lib/installer.js';

let failed = 0;
function expect(condition, what) {
  console.log(`${condition ? 'ok  ' : 'FAIL'} ${what}`);
  if (!condition) {
    failed++;
  }
}

// An XBE header: base address 0x10000, the certificate at base + 0x184, the
// title ID its third word -- the layout of the retail executable.
function fakeXbe(titleId, salt) {
  const bytes = new Uint8Array(4096);
  const view = new DataView(bytes.buffer);
  bytes.set([0x58, 0x42, 0x45, 0x48]);
  view.setUint32(0x104, 0x10000, true);
  view.setUint32(0x118, 0x10184, true);
  view.setUint32(0x184 + 8, titleId, true);
  bytes[4000] = salt;
  return bytes;
}

function memoryFile(filePath, bytes) {
  return { path: filePath, size: bytes.length, read: async (o, n) => bytes.subarray(o, o + n) };
}

function fileSink(target) {
  const fd = fs.openSync(target, 'w');
  return {
    async write(bytes) {
      fs.writeSync(fd, bytes);
    },
    async close() {
      fs.closeSync(fd);
    },
  };
}

function zipEntries(zip) {
  const out = execFileSync(process.env.PYTHON || 'python3', ['-c', `
import sys, zipfile
z = zipfile.ZipFile(sys.argv[1])
bad = z.testzip()
print("BAD " + bad if bad else "CRC-OK")
for i in z.infolist(): print(i.filename, i.file_size)
`, zip]).toString().trim().split(/\r?\n/);
  return { crcOk: out[0] === 'CRC-OK', entries: out.slice(1) };
}

const xbe = fakeXbe(TITLE_ID, 1);
const big = new Uint8Array(40 * 1024 * 1024).map((_, i) => (i * 7) & 0xff);
const game = [
  memoryFile('default.xbe', xbe),
  memoryFile('fpack/cmn0000.fpk', new Uint8Array([1, 2, 3])),
  memoryFile('media/bgm.xwb', new Uint8Array([4, 5])),
  memoryFile('movie/intro.wmv', big),
  memoryFile('update.xbe', new Uint8Array([6])),
  memoryFile('$SystemUpdate/xboxupd.xbe', new Uint8Array(10)),
  memoryFile('dump.nfo', new Uint8Array(5)),
];
const manifest = {
  version: 'test',
  builds: [{ edition: 'test disc', xbe_sha256: await sha256(xbe), nro: 'brextreme.nro', nro_sha256: 'x', settings: 'brextreme-settings.toml' }],
};
const release = {
  manifest,
  nro: new Uint8Array([0x4e, 0x52, 0x4f, 0x30]),
  settings: new TextEncoder().encode('fps_cap = 30\n'),
  licenses: new TextEncoder().encode('licences\n'),
  shaders: [{ name: 'abc_2.dk2', bytes: new Uint8Array([7, 8]) }],
};
const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'brextreme-nx-test-'));

expect(readTitleId(xbe) === TITLE_ID, 'title ID read from an XBE certificate');
const id = await identifyGame(game, manifest);
expect(id.build && id.tested && id.complete, 'a complete supported game is recognised');
expect(!id.game.some((f) => f.path.startsWith('$') || f.path === 'dump.nfo'), 'the update folder and notes are left out');

const nested = rootAtExecutable(game.map((f) => ({ ...f, path: `My Games/Bloody Roar Extreme/${f.path}` })));
expect(nested.some((f) => f.path === 'default.xbe') && nested.some((f) => f.path === 'media/bgm.xwb'),
  'a folder chosen one level too high is rooted at default.xbe');

const other = await identifyGame([memoryFile('default.xbe', fakeXbe(TITLE_ID, 2))], manifest);
expect(other.build && !other.tested, 'another copy with the title ID is accepted, marked untested');
const notGame = await identifyGame([memoryFile('default.xbe', fakeXbe(0x4d530004, 3))], manifest);
expect(!notGame.build && notGame.titleId !== TITLE_ID, 'another game is not mistaken for this one');

let size = 0;
const full = path.join(dir, 'brextreme-nx.zip');
await createPackage(game, release, fileSink(full), () => {}, () => {}, (s) => (size = s));
const fullZip = zipEntries(full);
expect(fullZip.crcOk, 'full package: every CRC checks');
expect(fs.statSync(full).size === size, `full package: announced size is exact (${size})`);
expect(JSON.stringify(fullZip.entries) === JSON.stringify([
  'brextreme-nx/brextreme.nro 4',
  'brextreme-nx/brextreme-settings.toml 13',
  'brextreme-nx/LICENSES.txt 9',
  'brextreme-nx/shadercache/abc_2.dk2 2',
  'brextreme-nx/game/default.xbe 4096',
  'brextreme-nx/game/fpack/cmn0000.fpk 3',
  'brextreme-nx/game/media/bgm.xwb 2',
  'brextreme-nx/game/movie/intro.wmv 41943040',
  'brextreme-nx/game/update.xbe 1',
]), 'full package: the expected files, in order');

const upd = path.join(dir, 'brextreme-nx-update.zip');
await createPackage([game[0]], release, fileSink(upd), () => {}, () => {}, (s) => (size = s), { update: true });
const updZip = zipEntries(upd);
expect(updZip.crcOk && fs.statSync(upd).size === size && updZip.entries.length === 3
  && !updZip.entries.some((e) => e.includes('brextreme-settings.toml')),
  'update package: program, licences and shader cache only (settings kept), from default.xbe alone');

let refused = false;
try {
  await createPackage([game[0]], release, fileSink(path.join(dir, 'x.zip')));
} catch {
  refused = true;
}
expect(refused, 'a full package needs the disc\'s fpack and media folders');

// the shader cache the manifest lists is the one in release/shadercache, file for file
const listed = JSON.parse(fs.readFileSync(new URL('../release/manifest.json', import.meta.url))).shadercache || [];
const cacheDir = new URL('../release/shadercache/', import.meta.url);
const onDisk = fs.existsSync(cacheDir) ? fs.readdirSync(cacheDir).sort() : [];
expect(JSON.stringify(listed) === JSON.stringify(onDisk), `release/manifest.json lists the ${onDisk.length} files of release/shadercache`);

const real = process.argv[2];
if (real) {
  const bytes = new Uint8Array(fs.readFileSync(real));
  const known = JSON.parse(fs.readFileSync(new URL('../release/manifest.json', import.meta.url)));
  const hash = await sha256(bytes);
  expect(readTitleId(bytes) === TITLE_ID, `real default.xbe: title ID 0x${(readTitleId(bytes) >>> 0).toString(16)}`);
  expect(known.builds.some((b) => b.xbe_sha256 === hash), 'real default.xbe: known to release/manifest.json');
}

fs.rmSync(dir, { recursive: true, force: true });
console.log(failed ? `${failed} failed` : 'all passed');
process.exit(failed ? 1 : 0);
