// Shared helpers for the runtime tests: build fixtures/examples with hal/wasm/build_app.mjs and
// run them headless with runtime/e32-core.js.
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import { fileURLToPath } from 'node:url';
import { buildApp } from '../../hal/wasm/build_app.mjs';
import { E32Core, MemoryFileStore, rgb565ToRgb } from '../../runtime/e32-core.js';

export const REPO = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..', '..');
export const FIXTURES = path.join(REPO, 'tests', 'runtime', 'fixtures');
export const TMP = fs.mkdtempSync(path.join(os.tmpdir(), 'e32-runtime-test-'));
export const BOARD_FILE = path.join(REPO, 'boards', 'fnk0114s.json');
export const board = () => JSON.parse(fs.readFileSync(BOARD_FILE, 'utf8'));

const built = new Map();
/** Build a project dir (fixture name or path) once per test process; returns app.wasm bytes. */
export async function build(nameOrDir) {
  const dir = path.isAbsolute(nameOrDir) ? nameOrDir : path.join(FIXTURES, nameOrDir);
  if (built.has(dir)) return built.get(dir);
  const out = path.join(TMP, path.basename(dir));
  const r = await buildApp({ project: dir, board: BOARD_FILE, out, log: () => {} });
  if (!r.ok) throw new Error(`build of ${dir} failed:\n${r.stderr}`);
  const bytes = fs.readFileSync(r.outputs[0]);
  built.set(dir, bytes);
  return bytes;
}

/** Create a core with captured logs. */
export async function start(nameOrDir, { boardPatch, files } = {}) {
  const b = board();
  if (boardPatch) boardPatch(b);
  const logs = [];
  const core = new E32Core({ board: b, log: (l) => logs.push(l), files: files || new MemoryFileStore() });
  await core.load(await build(nameOrDir));
  return { core, logs };
}

export const rgb = (c) => rgb565ToRgb(c);
export const C = {
  BLACK: 0x0000, WHITE: 0xFFFF, RED: 0xF800, GREEN: 0x07E0, BLUE: 0x001F, YELLOW: 0xFFE0,
  CYAN: 0x07FF, MAGENTA: 0xF81F, ORANGE: 0xFD20, DARKGRAY: 0x4208,
};
