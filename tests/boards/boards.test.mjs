// Board profiles (boards/*.json): every profile validates and runs in the emulator at its own
// resolution; every ESP32 profile generates a compilable e32_board.h (Linux profiles: tests/linux). With E32_TEST_ESP32=1 every profile is also
// built for its FQBN with arduino-cli (slow: minutes per board on a cold cache; build dirs are
// kept in .e32-cache/esp32/hello-<id>). Nothing is uploaded.
//
//   node --test tests/boards/
//   E32_TEST_ESP32=1 node --test tests/boards/
import assert from 'node:assert/strict';
import { execFileSync, spawnSync } from 'node:child_process';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import { test } from 'node:test';
import { fileURLToPath } from 'node:url';
import Ajv2020 from 'ajv/dist/2020.js';
import { generateBoardHeader } from '../../hal/esp32/board_header.mjs';
import { buildApp } from '../../hal/wasm/build_app.mjs';
import { E32Core, MemoryFileStore, rgb565ToRgb } from '../../runtime/e32-core.js';

const ROOT = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..', '..');
const BOARDS = path.join(ROOT, 'boards');
const HELLO = path.join(ROOT, 'examples', 'hello');
const PROBE = path.join(ROOT, 'tests', 'boards', 'fixtures', 'probe');
const TMP = fs.mkdtempSync(path.join(os.tmpdir(), 'e32-boards-test-'));
const ESP32 = process.env.E32_TEST_ESP32 === '1';

const files = fs.readdirSync(BOARDS).filter((f) => f.endsWith('.json') && f !== 'schema.json').sort();
const profiles = files.map((f) => ({ file: path.join(BOARDS, f), p: JSON.parse(fs.readFileSync(path.join(BOARDS, f), 'utf8')) }));
const isEsp32 = (p) => (p.target || 'esp32') === 'esp32';
const esp32Profiles = profiles.filter(({ p }) => isEsp32(p));
// Boards added in Phase 6. Each one must exist (see STATUS.md) and be marked unverified.
const NEW_BOARDS = ['cyd-2432s028', 'odroid-go', 'm5stack-core', 't-display-s3'];
// Expected logical resolution per profile (what e32_screen_w/h must return).
const EXPECTED = {
  fnk0114s: [480, 320], 'uno-q': [480, 320], 'cyd-2432s028': [320, 240], 'odroid-go': [320, 240], 'm5stack-core': [320, 240], 't-display-s3': [320, 170],
};

// ---- (1) validation ---------------------------------------------------------------------

test('npm run test:contract passes (all profiles validate, e32.h compiles)', () => {
  const r = spawnSync(process.execPath, [path.join(ROOT, 'tests', 'contract', 'check.mjs')], { encoding: 'utf8', timeout: 5 * 60 * 1000 });
  assert.equal(r.status, 0, r.stdout + r.stderr);
  assert.match(r.stdout, /PASS board profiles validate/);
});

test('every listed board has a profile', () => {
  for (const id of [...NEW_BOARDS, 'fnk0114s']) assert.ok(files.includes(`${id}.json`), `boards/${id}.json missing`);
});

const ajv = new Ajv2020({ allErrors: true, strict: true, allowUnionTypes: true });
const validate = ajv.compile(JSON.parse(fs.readFileSync(path.join(BOARDS, 'schema.json'), 'utf8')));

for (const { file, p } of profiles) {
  const id = path.basename(file, '.json');

  test(`${id}: schema and consistency`, () => {
    assert.ok(validate(p), ajv.errorsText(validate.errors));
    assert.equal(p.id, id);
    if (NEW_BOARDS.includes(id)) assert.equal(p.verified, false, 'not tested on hardware: must be "verified": false');
    const d = p.display;
    if (EXPECTED[id]) assert.deepEqual([d.width, d.height], EXPECTED[id]);
    // logical size = native size, turned by the rotation
    if (d.native_width && d.native_height) {
      const swapped = d.rotation % 2 === 1;
      assert.deepEqual([d.width, d.height], swapped ? [d.native_height, d.native_width] : [d.native_width, d.native_height]);
    }
    if (d.bus === 'spi') assert.ok(d.spi_hz > 0, 'spi_hz drives the emulator speed estimate');
    if (d.bus === 'parallel8') {
      assert.ok(d.bus_bytes_per_sec > 0, 'parallel buses need bus_bytes_per_sec');
      assert.equal(d.dma, false, 'TFT_eSPI has no DMA for the parallel bus');
      for (const k of ['d0', 'd1', 'd2', 'd3', 'd4', 'd5', 'd6', 'd7', 'wr', 'dc', 'cs']) assert.ok(Number.isInteger(d.pins[k]), `pins.${k}`);
    }
    if (p.psram) assert.ok(p.psram_bytes > 0);
    assert.ok(Array.isArray(p.notes) && p.notes.length > 0, 'notes cite the sources');
    if (!isEsp32(p)) {
      assert.equal(p.target, 'linux');
      assert.equal(p.input.bluepad32, false, 'Linux boards take pads through SDL (input.gamepads)');
      assert.equal(p.sd, null, 'Linux boards keep files in the filesystem (storage), not on an SD card');
      return;
    }
    if (p.input.bluepad32) assert.match(p.arduino_fqbn, /^esp32-bluepad32:/, 'Bluepad32 needs the esp32-bluepad32 core');
    if (p.mcu !== 'esp32') assert.equal(p.input.bluepad32, false, 'the HAL uses Bluepad32 on classic ESP32 only');
    if (p.input.known_pads) assert.ok((p.link_flags || []).includes('-Wl,--wrap=uni_bt_sdp_query_start'), 'known_pads needs the SDP wrap');
    if (p.audio) assert.ok(p.mcu === 'esp32' && p.audio.type === 'dac', 'only the classic ESP32 DAC is implemented');
    const flags = p.build_flags.join(' ');
    assert.match(flags, /-DUSER_SETUP_LOADED=1/);
    if (p.touch && p.touch.type === 'xpt2046' && !p.touch.shared_bus) assert.doesNotMatch(flags, /-DTOUCH_CS=/, 'own-bus touch must not use TFT_eSPI touch');
    // ADC buttons on one pin must not overlap (one GPIO read gives one button at most)
    const adc = p.buttons.filter((b) => b.adc);
    for (const a of adc) {
      assert.ok(a.adc.min <= a.adc.max && a.adc.min >= 0 && a.adc.max <= 4095, `${a.button} adc range`);
      for (const b of adc) if (a !== b && a.pin === b.pin) assert.ok(a.adc.max < b.adc.min || b.adc.max < a.adc.min, `${a.button}/${b.button} overlap`);
    }
  });

  if (!isEsp32(p)) continue;
  test(`${id}: generated e32_board.h compiles (host C++)`, () => {
    const dir = fs.mkdtempSync(path.join(TMP, `h-${id}-`));
    fs.writeFileSync(path.join(dir, 'e32_board.h'), generateBoardHeader(p, { appName: 'probe' }));
    const [W, H] = [p.display.width, p.display.height];
    fs.writeFileSync(path.join(dir, 't.cpp'), [
      '#include "e32.h"', '#include "e32_board.h"',
      'struct B { int pin; unsigned bit; int hi; int pull; };',
      'struct A { int pin; unsigned bit; int min, max; };',
      '#if E32_BOARD_BUTTON_COUNT > 0', 'static const B buttons[] = E32_BOARD_BUTTONS;',
      'static_assert(sizeof(buttons) / sizeof(buttons[0]) == E32_BOARD_BUTTON_COUNT, "buttons");', '#endif',
      '#ifdef E32_BOARD_ADC_BUTTONS', 'static const A adc[] = E32_BOARD_ADC_BUTTONS;',
      'static_assert(sizeof(adc) / sizeof(adc[0]) == E32_BOARD_ADC_BUTTON_COUNT, "adc");', '#endif',
      `static_assert(E32_SCREEN_W == ${W} && E32_SCREEN_H == ${H}, "size");`,
      'int main() {', '  int n = 0;',
      '#if E32_BOARD_BUTTON_COUNT > 0', '  for (const B &b : buttons) n += b.pin >= 0 && b.bit != 0;', '#endif',
      '#ifdef E32_BOARD_ADC_BUTTONS', '  for (const A &a : adc) n += a.min <= a.max && a.bit != 0;', '#endif',
      '  return n == E32_BOARD_BUTTON_COUNT + E32_BOARD_ADC_BUTTON_COUNT ? 0 : 1;', '}', ''].join('\n'));
    // e32_internal.h's default for boards without ADC buttons
    fs.writeFileSync(path.join(dir, 't.cpp'), fs.readFileSync(path.join(dir, 't.cpp'), 'utf8').replace('#include "e32_board.h"',
      '#include "e32_board.h"\n#ifndef E32_BOARD_ADC_BUTTON_COUNT\n#define E32_BOARD_ADC_BUTTON_COUNT 0\n#endif'));
    execFileSync('c++', ['-std=gnu++17', '-Wall', '-Wextra', '-Werror', '-I', path.join(ROOT, 'hal', 'include'), '-I', dir,
      path.join(dir, 't.cpp'), '-o', path.join(dir, 't')]);
    execFileSync(path.join(dir, 't'));
  });
}

test('board header: own-bus touch, ADC buttons and shared SD come out of the profiles', () => {
  const by = Object.fromEntries(profiles.map(({ p }) => [p.id, p]));
  const defs = (p) => Object.fromEntries([...generateBoardHeader(p).matchAll(/^#define (\w+)\s+(.*?)(?:\s+\/\*.*\*\/)?$/gm)].map((m) => [m[1], m[2].trim()]));
  const cyd = defs(by['cyd-2432s028']);
  assert.equal(cyd.E32_TOUCH_BITBANG, '1');
  assert.deepEqual([cyd.E32_TOUCH_PIN_SCLK, cyd.E32_TOUCH_PIN_MOSI, cyd.E32_TOUCH_PIN_MISO, cyd.E32_TOUCH_PIN_CS, cyd.E32_TOUCH_PIN_IRQ], ['25', '32', '39', '33', '36']);
  const go = defs(by['odroid-go']);
  assert.equal(go.E32_BOARD_ADC_BUTTON_COUNT, '4');
  assert.equal(go.E32_BOARD_BUTTON_COUNT, '6');
  assert.equal(go.E32_SD_SHARED, '1');
  assert.equal(go.E32_HAS_SD, '1');
  assert.equal(go.E32_AUDIO_AMP_PIN, '25');
  assert.equal(go.E32_HAS_PSRAM, '1');
  const m5 = defs(by['m5stack-core']);
  assert.equal(m5.E32_SD_SHARED, '1');
  assert.equal(m5.E32_AUDIO_DAC_CHANNEL, '1');
  const s3 = defs(by['t-display-s3']);
  assert.equal(s3.E32_HAS_BLUEPAD32, '0');
  assert.equal(s3.E32_DISPLAY_DMA, '0');
  // the FNK0114S header gets none of the optional sections
  const fnk = defs(by.fnk0114s);
  for (const k of ['E32_TOUCH_BITBANG', 'E32_BOARD_ADC_BUTTON_COUNT', 'E32_SD_SHARED']) assert.equal(fnk[k], undefined, k);
});

// ---- (3) emulator -----------------------------------------------------------------------

const wasmCache = new Map();
async function wasmFor(project, file, id) {
  const key = `${project}|${id}`;
  if (wasmCache.has(key)) return wasmCache.get(key);
  const r = await buildApp({ project, board: file, out: path.join(TMP, `${path.basename(project)}-${id}`), log: () => {} });
  assert.ok(r.ok, `wasm build failed:\n${r.stderr}`);
  const bytes = fs.readFileSync(r.outputs[0]);
  wasmCache.set(key, bytes);
  return bytes;
}

async function run(project, file, p) {
  const logs = [];
  const core = new E32Core({ board: p, log: (l) => logs.push(l), files: new MemoryFileStore() });
  await core.load(await wasmFor(project, file, p.id));
  return { core, logs };
}

for (const { file, p } of profiles) {
  const id = p.id;
  const W = p.display.width, H = p.display.height;

  test(`${id}: emulator runs the probe at ${W}x${H}`, async () => {
    const { core, logs } = await run(PROBE, file, p);
    const line = logs.find((l) => l.startsWith('probe '));
    assert.ok(line, logs.join('\n'));
    assert.ok(line.startsWith(`probe ${id} ${p.name} ${W}x${H} `), line);
    const caps = Object.fromEntries([...line.matchAll(/(\w+)=(\d)/g)].map((m) => [m[1], m[2] === '1']));
    assert.equal(caps.touch, !!p.touch, 'touch');
    assert.equal(caps.pad, !!(p.input.bluepad32 || p.input.gamepads), 'pad');
    assert.equal(caps.buttons, p.buttons.length > 0, 'buttons');
    assert.equal(caps.audio, !!p.audio, 'audio');
    assert.equal(caps.storage, !!(p.sd || p.storage), 'storage');
    assert.equal(caps.psram, !!p.psram, 'psram');
    assert.equal(core.W, W);
    assert.equal(core.H, H);
    core.frame(0);
    const c = (v) => rgb565ToRgb(v);
    assert.deepEqual(core.pixel(0, 0), c(0xF800));
    assert.deepEqual(core.pixel(W - 1, 0), c(0x07E0));
    assert.deepEqual(core.pixel(0, H - 1), c(0x001F));
    assert.deepEqual(core.pixel(W - 1, H - 1), c(0xFFFF));
    assert.deepEqual(core.pixel(W >> 1, H >> 1), c(0xFFE0));
    assert.deepEqual(core.pixel(1, 1), [0, 0, 0]);
    // app_init's present already sent the black screen: only the bands with markers go out
    assert.ok(core.last.bytesSent > 0 && core.last.bytesSent < W * H * 2 && core.last.bytesSent % (W * 2) === 0, `bytes ${core.last.bytesSent}`);
    if (p.display.bus !== 'video') assert.ok(core.last.spiMs > 0, 'the profile gives a bus speed estimate');
    core.frame(16);
    assert.equal(core.last.bytesSent, 0, 'unchanged frame: every band skipped');
  });

  test(`${id}: examples/hello renders and animates`, async () => {
    const { core, logs } = await run(HELLO, file, p);
    assert.ok(logs.some((l) => l === `hello on ${p.name} (${W}x${H}), free heap ${p.free_heap_bytes}`), logs.join('\n'));
    core.frame(0);
    const bg = core.pixel(0, H - 1);
    assert.deepEqual(core.pixel(W >> 1, H >> 1), rgb565ToRgb(0xF800), 'ball starts at the centre');
    let frames = 0;
    for (let i = 0; i < 30; i++) { core.frame(16); frames++; }
    assert.equal(frames, 30);
    assert.ok(core.last.bytesSent > 0 && core.last.bytesSent < W * H * 2, `only the ball's bands change (${core.last.bytesSent})`);
    assert.deepEqual(core.pixel(W - 1, H - 1), bg);
    if (p.touch) {
      core.frame(16, { touch: true, tx: 40, ty: 40 });
      assert.deepEqual(core.pixel(40, 40), rgb565ToRgb(0xF800), 'touch moves the ball');
    }
  });
}

// ---- (2) ESP32 builds (E32_TEST_ESP32=1) ------------------------------------------------

let haveCli = true;
try { execFileSync('arduino-cli', ['version'], { stdio: 'ignore' }); } catch { haveCli = false; }
const TIMEOUT = 30 * 60 * 1000;

for (const { file, p } of esp32Profiles) {
  const skip = !ESP32 ? 'set E32_TEST_ESP32=1 (slow)' : !haveCli ? 'arduino-cli not installed' : false;
  test(`${p.id}: examples/hello builds for ${p.arduino_fqbn.split(':').slice(0, 3).join(':')}`, { skip, timeout: TIMEOUT }, () => {
    const buildDir = path.join(ROOT, '.e32-cache', 'esp32', `hello-${p.id}`);
    const r = spawnSync(process.execPath, [path.join(ROOT, 'hal', 'esp32', 'build_app.mjs'), '--project', HELLO, '--board', file, '--build-dir', buildDir, '--json'],
      { encoding: 'utf8', timeout: TIMEOUT, maxBuffer: 64 * 1024 * 1024 });
    const lines = (r.stdout || '').trim().split('\n');
    const json = JSON.parse(lines[lines.length - 1] || '{}');
    assert.equal(r.status, 0, (r.stderr || '').slice(-4000));
    assert.equal(json.ok, true);
    assert.ok(json.outputs.some((f) => f.endsWith('sketch.ino.bin') && fs.existsSync(f)));
    const s = json.size;
    assert.ok(s && s.flash > 100000 && s.flash < s.flashMax, JSON.stringify(s));
    console.log(`${p.id}: ${JSON.stringify(s)} in ${json.durationMs} ms`);
  });
}
