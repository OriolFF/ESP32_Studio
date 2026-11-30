// Linux boards (hal/linux, the Arduino UNO Q): the generated board header, the native build, the
// pixels it renders (must equal the browser emulator's), storage, and the upload flow on the
// "board" (a fake ssh that runs the board-side scripts here, under a temporary HOME).
//
// The native build needs make, a C/C++ compiler and SDL2 (macOS: brew install sdl2); those tests
// are skipped without sdl2-config.
//
//   node --test tests/linux/
import assert from 'node:assert/strict';
import { spawnSync } from 'node:child_process';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import { test } from 'node:test';
import { fileURLToPath } from 'node:url';
import { generateLinuxBoardHeader, linuxCaps } from '../../hal/linux/board_config.mjs';
import { build, mapLine, prepareStage } from '../../hal/linux/build_app.mjs';
import { isLinuxDevice, listSshHosts, parseDevice, shQuote } from '../../hal/linux/remote.mjs';
import { buildApp } from '../../hal/wasm/build_app.mjs';
import { E32Core, MemoryFileStore, boardCaps } from '../../runtime/e32-core.js';

const ROOT = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..', '..');
const BOARD_FILE = path.join(ROOT, 'boards', 'uno-q.json');
const BOARD = JSON.parse(fs.readFileSync(BOARD_FILE, 'utf8'));
const PROBE = path.join(ROOT, 'tests', 'boards', 'fixtures', 'probe');
const IO = path.join(ROOT, 'tests', 'runtime', 'fixtures', 'io');
const HELLO = path.join(ROOT, 'examples', 'hello');
const UI_DEMO = path.join(ROOT, 'examples', 'ui_demo');
const FAKE_SSH = path.join(ROOT, 'tests', 'linux', 'fixtures', 'fake_ssh.mjs');
const TMP = fs.mkdtempSync(path.join(os.tmpdir(), 'e32-linux-test-'));

const haveSdl = spawnSync('sdl2-config', ['--version']).status === 0;
const NO_SDL = haveSdl ? false : 'SDL2 not installed (brew install sdl2)';

// ---- profile + header ---------------------------------------------------------------------

test('uno-q profile: Linux target, emulator caps match the native HAL caps', () => {
  assert.equal(BOARD.target, 'linux');
  assert.equal(BOARD.display.bus, 'video');
  assert.equal(linuxCaps(BOARD), boardCaps(BOARD));
  // touch (pointer), pads, audio, storage, framebuffer
  assert.equal(linuxCaps(BOARD), 1 | 2 | 8 | 16 | 64);
});

test('generated e32_board.h has the profile values', () => {
  const h = generateLinuxBoardHeader(BOARD, { appName: 'My Game!' });
  const defs = Object.fromEntries([...h.matchAll(/^#define (\w+)[ \t]+(.*?)(?:[ \t]+\/\*.*\*\/)?$/gm)].map((m) => [m[1], m[2].trim()]));
  assert.equal(defs.E32_BOARD_ID, '"uno-q"');
  assert.equal(defs.E32_BOARD_NAME, '"Arduino UNO Q"');
  assert.equal(defs.E32_APP_NAME, '"my_game"');
  assert.equal(defs.E32_SCREEN_W, '480');
  assert.equal(defs.E32_SCREEN_H, '320');
  assert.equal(defs.E32_DRAW_LIST_BYTES, '65536u');
  assert.equal(defs.E32_CAPS, `${boardCaps(BOARD)}u`);
});

test('stage: an ESP32 profile is refused; file names make cannot handle are refused', () => {
  assert.throws(() => prepareStage({ projectDir: HELLO, boardFile: path.join(ROOT, 'boards', 'fnk0114s.json'), buildDir: path.join(TMP, 'x') }), /not a Linux board/);
  const proj = fs.mkdtempSync(path.join(TMP, 'sp-'));
  fs.writeFileSync(path.join(proj, 'main.cpp'), '#include "e32.h"\nvoid app_init(void){}\nvoid app_frame(uint32_t){}\n');
  fs.writeFileSync(path.join(proj, 'my file.h'), '');
  assert.throws(() => prepareStage({ projectDir: proj, boardFile: BOARD_FILE, buildDir: path.join(TMP, 'y') }), /file name not supported/);
});

test('compiler paths map back to the project and hal/', () => {
  const maps = [['app/', '/p/'], ['e32/common/', '/r/hal/common/']];
  assert.equal(mapLine('app/main.cpp:3:5: error: x', maps), '/p/main.cpp:3:5: error: x');
  assert.equal(mapLine('In file included from app/a.h:2,', maps), 'In file included from /p/a.h:2,');
  assert.equal(mapLine('e32/common/e32_render.c:1:1: warning: y', maps), '/r/hal/common/e32_render.c:1:1: warning: y');
  assert.equal(mapLine('./app/x.c:1:1: note: z', maps), '/p/x.c:1:1: note: z');
  assert.equal(mapLine('the app/ folder', maps), 'the /p/ folder'); // harmless: only paths reach the parser
});

test('devices: ssh/adb names are parsed and validated', () => {
  assert.deepEqual(parseDevice('ssh:arduino@uno-q.local'), { kind: 'ssh', host: 'arduino@uno-q.local' });
  assert.deepEqual(parseDevice('adb:ABC123'), { kind: 'adb', serial: 'ABC123' });
  for (const bad of ['/dev/cu.usbserial-1', 'ssh:a b', 'ssh:x;rm -rf /', 'adb:', 'ssh:$(id)']) assert.equal(isLinuxDevice(bad), false, bad);
  assert.deepEqual(listSshHosts([{ linux: { ssh_host: 'arduino@q1' } }, {}], { E32_LINUX_HOSTS: 'root@10.0.0.5, ssh:me@q2' }),
    ['ssh:root@10.0.0.5', 'ssh:me@q2', 'ssh:arduino@q1']);
  assert.equal(shQuote("it's"), `'it'\\''s'`);
});

// ---- native build + run -------------------------------------------------------------------

async function nativeBuild(project, name) {
  const r = await build({ project, board: BOARD_FILE, buildDir: path.join(TMP, name), log: () => {} });
  assert.ok(r.ok, r.error);
  return r.outputs[0];
}

function runHeadless(bin, { frames = 60, env = {} } = {}) {
  const shot = path.join(TMP, `shot-${path.basename(path.dirname(path.dirname(bin)))}-${frames}.ppm`);
  const r = spawnSync(bin, [], { encoding: 'utf8', timeout: 30_000, env: { ...process.env, E32_HEADLESS: '1', E32_FRAMES: String(frames), E32_SCREENSHOT: shot, ...env } });
  assert.equal(r.status, 0, r.stdout + r.stderr);
  const ppm = fs.readFileSync(shot);
  const header = `P6\n${BOARD.display.width} ${BOARD.display.height}\n255\n`;
  assert.equal(ppm.subarray(0, header.length).toString(), header);
  return { stdout: r.stdout, rgb: ppm.subarray(header.length) };
}

async function emulate(project, frames) {
  const r = await buildApp({ project, board: BOARD_FILE, out: path.join(TMP, `wasm-${path.basename(project)}`), log: () => {} });
  assert.ok(r.ok, r.stderr);
  const logs = [];
  const core = new E32Core({ board: BOARD, log: (l) => logs.push(l), files: new MemoryFileStore() });
  await core.load(fs.readFileSync(r.outputs[0]));
  for (let i = 0; i < frames; i++) core.frame(i === 0 ? 0 : 16);
  const rgb = Buffer.alloc(core.W * core.H * 3);
  for (let i = 0; i < core.W * core.H; i++) { rgb[i * 3] = core.rgba[i * 4]; rgb[i * 3 + 1] = core.rgba[i * 4 + 1]; rgb[i * 3 + 2] = core.rgba[i * 4 + 2]; }
  return { rgb, logs };
}

function diffCount(a, b) {
  let n = 0;
  for (let i = 0; i < a.length; i += 3) if (a[i] !== b[i] || a[i + 1] !== b[i + 1] || a[i + 2] !== b[i + 2]) n++;
  return n;
}

for (const [name, project] of [['probe', PROBE], ['hello', HELLO], ['ui_demo', UI_DEMO]]) {
  test(`${name}: native Linux build renders the same pixels as the emulator after 60 frames`, { skip: NO_SDL }, async () => {
    const bin = await nativeBuild(project, `native-${name}`);
    const native = runHeadless(bin, { env: { E32_DATA_DIR: path.join(TMP, `data-${name}`) } });
    assert.match(native.stdout, /^\[e32\] Arduino UNO Q \(uno-q\), app "/m);
    const emu = await emulate(project, 60);
    assert.equal(native.rgb.length, emu.rgb.length);
    assert.equal(diffCount(native.rgb, emu.rgb), 0, 'pixels differ from the emulator');
  });
}

test('io: storage round trip in the data folder, target is LINUX', { skip: NO_SDL }, async () => {
  // The io fixture writes save.bin when A is pressed; we can't press keys headless, so write
  // the file where the HAL looks and check that app_init reads it back.
  const bin = await nativeBuild(IO, 'native-io');
  const data = path.join(TMP, 'data-io');
  fs.mkdirSync(path.join(data, 'io'), { recursive: true });
  fs.writeFileSync(path.join(data, 'io', 'save.bin'), 'from disk');
  const r = runHeadless(bin, { frames: 2, env: { E32_DATA_DIR: data } });
  assert.match(r.stdout, /init read=9 'from disk' has_storage=1 target=3/);
  assert.match(r.stdout, /bad name write=-1/);
});

test('a compile error comes back with the project path and line', { skip: NO_SDL }, async () => {
  const proj = fs.mkdtempSync(path.join(TMP, 'err-'));
  fs.writeFileSync(path.join(proj, 'main.cpp'), '#include "e32.h"\nvoid app_init(void) { nope(); }\nvoid app_frame(uint32_t) {}\n');
  const lines = [];
  const r = await build({ project: proj, board: BOARD_FILE, buildDir: path.join(TMP, 'err-build'), log: (l) => lines.push(l) });
  assert.equal(r.ok, false);
  assert.ok(lines.some((l) => l.startsWith(`${proj}/main.cpp:2:`) && /error/.test(l)), lines.join('\n'));
});

// ---- upload to a "board" (fake ssh, temporary HOME) ----------------------------------------

test('upload: sends, builds on the board, starts the app, rebuilds incrementally, restarts', { skip: NO_SDL, timeout: 120_000 }, async () => {
  const home = fs.mkdtempSync(path.join(TMP, 'home-'));
  const env = { E32_SSH: FAKE_SSH, FAKE_HOME: home, E32_HEADLESS: '1' };
  const saved = {};
  for (const [k, v] of Object.entries(env)) { saved[k] = process.env[k]; process.env[k] = v; }
  const proj = fs.mkdtempSync(path.join(TMP, 'up-'));
  fs.cpSync(HELLO, proj, { recursive: true });
  const lines = [];
  const up = () => build({ project: proj, board: BOARD_FILE, buildDir: path.join(TMP, 'up-build'), upload: true, port: 'ssh:arduino@fake', log: (l) => lines.push(l) });
  const pidFile = path.join(home, 'e32', 'app.pid');
  const alive = (pid) => { try { process.kill(pid, 0); return true; } catch { return false; } };
  try {
    const r1 = await up();
    assert.ok(r1.ok, `${r1.error}\n${lines.join('\n')}`);
    assert.equal(r1.port, 'ssh:arduino@fake');
    const app = path.join(home, 'e32', 'apps', 'hello');
    assert.ok(fs.existsSync(path.join(app, 'out', 'app')));
    assert.ok(fs.existsSync(path.join(app, 'src', 'app', 'main.cpp')));
    const pid1 = Number(fs.readFileSync(pidFile, 'utf8'));
    assert.ok(alive(pid1), 'the app runs after upload');
    assert.equal(fs.readFileSync(path.join(home, 'e32', 'current'), 'utf8').trim(), 'hello');
    assert.match(fs.readFileSync(path.join(home, 'e32', 'app.log'), 'utf8'), /hello on Arduino UNO Q/);

    // second upload with one changed file: only main.cpp recompiles, the old app is replaced
    const halObj = path.join(app, 'out', 'obj', 'e32', 'common', 'e32_render.c.o');
    const halTime = fs.statSync(halObj).mtimeMs;
    fs.appendFileSync(path.join(proj, 'main.cpp'), '\n// changed\n');
    fs.writeFileSync(path.join(proj, 'extra.h'), '#define EXTRA 1\n');
    lines.length = 0;
    const r2 = await up();
    assert.ok(r2.ok, `${r2.error}\n${lines.join('\n')}`);
    assert.equal(fs.statSync(halObj).mtimeMs, halTime, 'unchanged HAL objects are not rebuilt');
    assert.ok(lines.some((l) => /main\.cpp/.test(l) && /c\+\+|clang|g\+\+/.test(l)), 'main.cpp recompiled');
    assert.ok(fs.existsSync(path.join(app, 'src', 'app', 'extra.h')));
    const pid2 = Number(fs.readFileSync(pidFile, 'utf8'));
    assert.notEqual(pid2, pid1);
    await new Promise((r) => setTimeout(r, 300));
    assert.ok(!alive(pid1), 'the previous app was stopped');
    assert.ok(alive(pid2));

    // deleted project files disappear from the board copy
    fs.rmSync(path.join(proj, 'extra.h'));
    assert.ok((await up()).ok);
    assert.ok(!fs.existsSync(path.join(app, 'src', 'app', 'extra.h')));

    // a compile error on the board maps back to the project file
    fs.writeFileSync(path.join(proj, 'main.cpp'), '#include "e32.h"\nvoid app_init(void) { nope(); }\nvoid app_frame(uint32_t) {}\n');
    lines.length = 0;
    const bad = await up();
    assert.equal(bad.ok, false);
    assert.equal(bad.error, 'compile failed on the board');
    assert.ok(lines.some((l) => l.startsWith(`${proj}/main.cpp:2:`)), lines.join('\n'));
  } finally {
    try { process.kill(Number(fs.readFileSync(pidFile, 'utf8')), 'SIGKILL'); } catch {}
    for (const [k, v] of Object.entries(saved)) { if (v === undefined) delete process.env[k]; else process.env[k] = v; }
  }
});

test('upload: an unreachable board fails fast with ssh\'s reason', async () => {
  const saved = { E32_SSH: process.env.E32_SSH, FAKE_SSH_UNREACHABLE: process.env.FAKE_SSH_UNREACHABLE };
  process.env.E32_SSH = FAKE_SSH;
  process.env.FAKE_SSH_UNREACHABLE = 'arduino@gone';
  try {
    const r = await build({ project: HELLO, board: BOARD_FILE, buildDir: path.join(TMP, 'gone'), upload: true, port: 'ssh:arduino@gone', log: () => {} });
    assert.equal(r.ok, false);
    assert.match(r.error, /could not reach ssh:arduino@gone: .*timed out/);
  } finally {
    for (const [k, v] of Object.entries(saved)) { if (v === undefined) delete process.env[k]; else process.env[k] = v; }
  }
});
