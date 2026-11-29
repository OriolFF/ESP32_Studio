// Headless smoke tests for the example apps: each one is built for the browser emulator, run
// for a few hundred frames with scripted input, and checked for traps, draw-list overflow,
// heap use and sensible pixels.
//
//   node --test tests/examples/
//
// Set E32_EXAMPLES_PNG=<dir> to also save screenshots (PNG) of each example there.
import { test } from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import zlib from 'node:zlib';
import { REPO, build, board } from '../runtime/helpers.mjs';
import { E32Core, MemoryFileStore, BUTTONS } from '../../runtime/e32-core.js';

const EX = (name) => path.join(REPO, 'examples', name);
const HEAP_BUDGET = 60000;
const PNG_DIR = process.env.E32_EXAMPLES_PNG || '';

// ---- harness ------------------------------------------------------------------------------

async function run(name, { files = new MemoryFileStore() } = {}) {
  const logs = [];
  const core = new E32Core({ board: board(), log: (l) => logs.push(l), files });
  await core.load(await build(EX(name)));
  const stats = { maxList: 0, maxCommands: 0, maxHeap: 0, frames: 0, dropped: 0 };
  const note = (s) => {
    stats.frames++;
    stats.maxList = Math.max(stats.maxList, s.listBytes);
    stats.maxCommands = Math.max(stats.maxCommands, s.commands);
    stats.maxHeap = Math.max(stats.maxHeap, s.heapPeak);
    stats.dropped += s.dropped;
  };
  note(core.last);
  /** Run n frames of dt ms with the same input (or input(i) per frame). */
  const frames = (n, input = {}, dt = 33) => {
    for (let i = 0; i < n; i++) note(core.frame(dt, typeof input === 'function' ? input(i) : input));
    return core.last;
  };
  /** Press (one frame held) then release (one frame). */
  const tap = (buttons) => { frames(1, { buttons }); frames(1, {}); };
  const touchTap = (tx, ty) => { frames(1, { touch: true, tx, ty }); frames(1, {}); };
  return { core, logs, files, stats, frames, tap, touchTap };
}

function checkHealth(name, r) {
  const { logs, stats, core } = r;
  assert.equal(core.crashed, null, `${name}: crashed`);
  assert.equal(stats.dropped, 0, `${name}: draw list dropped commands`);
  assert.ok(!logs.some((l) => /overflow|over budget|unsupported import/i.test(l)), `${name}: bad log line:\n${logs.join('\n')}`);
  assert.ok(stats.maxHeap <= HEAP_BUDGET, `${name}: heap peak ${stats.maxHeap} > ${HEAP_BUDGET}`);
  assert.ok(stats.maxList < 16384 * 0.75, `${name}: draw list ${stats.maxList} B is too close to the 16 KB limit`);
  console.log(`# ${name}: ${stats.frames} frames, draw list max ${stats.maxList} B / ${stats.maxCommands} cmds, heap peak ${stats.maxHeap} B`);
}

/** Pixels in a rect whose RGB matches pred. */
function count(core, x0, y0, w, h, pred) {
  let n = 0;
  for (let y = y0; y < y0 + h; y++) for (let x = x0; x < x0 + w; x++) if (pred(core.pixel(x, y))) n++;
  return n;
}
const near = (c, [r, g, b], tol = 24) => Math.abs(c[0] - r) <= tol && Math.abs(c[1] - g) <= tol && Math.abs(c[2] - b) <= tol;
/** A coarse hash of the screen, to see whether frames differ. */
function screenHash(core) {
  let h = 0;
  const d = core.rgba;
  for (let i = 0; i < d.length; i += 4) h = (Math.imul(h, 31) + d[i] + (d[i + 1] << 8) + (d[i + 2] << 16)) | 0;
  return h;
}

// ---- PNG (no dependencies) -----------------------------------------------------------------
const CRC = new Int32Array(256).map((_, n) => { let c = n; for (let k = 0; k < 8; k++) c = c & 1 ? 0xEDB88320 ^ (c >>> 1) : c >>> 1; return c; });
const crc32 = (buf) => { let c = -1; for (const b of buf) c = CRC[(c ^ b) & 255] ^ (c >>> 8); return (c ^ -1) >>> 0; };
function chunk(type, data) {
  const len = Buffer.alloc(4); len.writeUInt32BE(data.length);
  const td = Buffer.concat([Buffer.from(type, 'ascii'), data]);
  const crc = Buffer.alloc(4); crc.writeUInt32BE(crc32(td));
  return Buffer.concat([len, td, crc]);
}
function savePng(core, file) {
  if (!PNG_DIR) return;
  const { W, H, rgba } = core;
  const raw = Buffer.alloc((W * 3 + 1) * H);
  for (let y = 0; y < H; y++) {
    raw[y * (W * 3 + 1)] = 0;
    for (let x = 0; x < W; x++) {
      const s = (y * W + x) * 4, d = y * (W * 3 + 1) + 1 + x * 3;
      raw[d] = rgba[s]; raw[d + 1] = rgba[s + 1]; raw[d + 2] = rgba[s + 2];
    }
  }
  const ihdr = Buffer.alloc(13);
  ihdr.writeUInt32BE(W, 0); ihdr.writeUInt32BE(H, 4); ihdr[8] = 8; ihdr[9] = 2;
  fs.mkdirSync(PNG_DIR, { recursive: true });
  fs.writeFileSync(path.join(PNG_DIR, file), Buffer.concat([
    Buffer.from([0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A]),
    chunk('IHDR', ihdr), chunk('IDAT', zlib.deflateSync(raw)), chunk('IEND', Buffer.alloc(0)),
  ]));
}

// ---- hello ---------------------------------------------------------------------------------

test('hello: bounces, reacts to touch', async () => {
  const r = await run('hello');
  r.frames(60);
  // the title text is white at the top left
  assert.ok(count(r.core, 8, 8, 200, 16, (c) => near(c, [255, 255, 255])) > 50, 'title text');
  // touch moves the ball: red pixels around the touch point
  r.frames(2, { touch: true, tx: 300, ty: 200 });
  assert.ok(count(r.core, 286, 186, 28, 28, (c) => near(c, [255, 0, 0])) > 300, 'ball under the finger');
  savePng(r.core, 'hello.png');
  r.frames(200, (i) => ({ buttons: i % 50 < 25 ? BUTTONS.RIGHT : BUTTONS.A }));
  checkHealth('hello', r);
});

// ---- touch_paint ---------------------------------------------------------------------------

test('touch_paint: paints a stroke, saves and reloads the canvas', async () => {
  const files = new MemoryFileStore();
  const r = await run('touch_paint', { files });
  r.frames(5);
  // pick red (swatch 2) then draw a horizontal stroke
  r.touchTap(4 + 2 * 34 + 15, 16);
  r.frames(40, (i) => ({ touch: true, tx: 100 + i * 6, ty: 180 }));
  r.frames(3);
  assert.ok(count(r.core, 100, 170, 240, 20, (c) => near(c, [255, 0, 0])) > 500, 'red stroke');
  assert.ok(files.get('canvas.bin'), 'canvas saved');
  savePng(r.core, 'touch_paint.png');
  // pad: move the cursor and paint with A
  r.frames(30, { buttons: BUTTONS.DOWN });
  r.frames(30, { buttons: BUTTONS.A | BUTTONS.LEFT });
  r.frames(200);
  checkHealth('touch_paint', r);

  const again = await run('touch_paint', { files });
  again.frames(2);
  assert.ok(again.logs.includes('touch_paint: canvas loaded'));
  assert.ok(count(again.core, 100, 170, 240, 20, (c) => near(c, [255, 0, 0])) > 500, 'stroke reloaded');
});

// ---- arcade --------------------------------------------------------------------------------

test('arcade: title, play, flash, game over, high score persists', async () => {
  const files = new MemoryFileStore();
  const r = await run('arcade', { files });
  r.frames(20);
  // title: "GLOWMOTH" in yellow at scale 6 around y = 66..114
  assert.ok(count(r.core, 60, 60, 360, 56, (c) => near(c, [255, 222, 0], 40)) > 1500, 'title text');
  savePng(r.core, 'arcade_title.png');
  const titleHash = screenHash(r.core);
  r.frames(1);
  assert.notEqual(screenHash(r.core), titleHash, 'title screen is animated (cave scrolls)');

  r.tap(BUTTONS.START);
  assert.ok(r.logs.includes('arcade: start'), r.logs.join('\n'));
  r.frames(5);
  // HUD: white "SCORE" text in the top band
  assert.ok(count(r.core, 4, 0, 140, 16, (c) => near(c, [255, 255, 255])) > 100, 'HUD score text');

  // fly a bit: up, down, flash
  r.frames(35, { buttons: BUTTONS.UP });
  r.frames(35, { buttons: BUTTONS.DOWN });
  r.tap(BUTTONS.A);
  r.frames(4);
  savePng(r.core, 'arcade_play.png');

  // pause freezes the scene
  r.tap(BUTTONS.START);
  r.frames(2);
  const pausedHash = screenHash(r.core);
  r.frames(10);
  assert.equal(screenHash(r.core), pausedHash, 'paused screen is static');
  assert.ok(count(r.core, 180, 140, 120, 30, (c) => near(c, [255, 255, 255])) > 100, 'PAUSED text');
  r.tap(BUTTONS.START);

  // touch: steer toward a point, then tap the lamp button
  r.frames(30, { touch: true, tx: 200, ty: 200 });
  r.frames(2);
  r.touchTap(480 - 34, 320 - 34);

  // do nothing until the game ends (walls, bats or the lantern running out)
  let n = 0;
  while (!r.logs.some((l) => l.startsWith('arcade: game over')) && n++ < 8000) r.frames(1);
  const over = r.logs.find((l) => l.startsWith('arcade: game over'));
  assert.ok(over, 'game over reached');
  const hits = r.logs.filter((l) => l.startsWith('arcade: hit')).length;
  assert.equal(hits, 3, 'three lives lost');
  r.frames(40);
  savePng(r.core, 'arcade_gameover.png');
  assert.ok(count(r.core, 100, 100, 280, 36, (c) => near(c, [255, 0, 0], 40)) > 300, 'GAME OVER text');
  const score = Number(/score=(\d+)/.exec(over)[1]);
  assert.ok(score > 0, 'scored');
  const save = files.get('hiscore.bin');
  assert.ok(save && save.length === 8, 'hiscore.bin written');
  assert.equal(new DataView(save.buffer, save.byteOffset).getUint32(4, true), score);

  // START restarts
  r.tap(BUTTONS.START);
  assert.equal(r.logs.filter((l) => l === 'arcade: start').length, 2);
  r.frames(100, (i) => ({ buttons: (i % 20 < 10 ? BUTTONS.UP : BUTTONS.DOWN) | (i % 15 === 0 ? BUTTONS.A : 0) }));
  checkHealth('arcade', r);

  // a fresh instance loads the high score
  const again = await run('arcade', { files });
  assert.ok(again.logs.includes(`arcade: hiscore ${score}`), again.logs.join('\n'));
});

// ---- ui_demo -------------------------------------------------------------------------------

test('ui_demo: focus navigation, slider, toggle, list drag, settings persist', async () => {
  const files = new MemoryFileStore();
  const r = await run('ui_demo', { files });
  r.frames(10);
  savePng(r.core, 'ui_demo.png');
  const logs = () => r.logs.join('\n');

  // the screen is static when nothing happens: no band is re-sent
  r.frames(3);
  assert.equal(r.core.last.bandsSent, 0, 'idle frames send no bands');

  // pad: move focus to the slider and push it right
  const before = /volume=(\d+)/.exec(r.logs.find((l) => l.startsWith('ui_demo: settings')) || 'volume=60');
  const v0 = Number(before[1]);
  const sliderKnob = () => {
    // find the knob: the brightest column of the slider track row
    let best = -1, bx = -1;
    for (let x = 0; x < 260; x++) { const c = r.core.pixel(x, SLIDER_Y); const s = c[0] + c[1] + c[2]; if (s > best) { best = s; bx = x; } }
    return bx;
  };
  // the slider is the 5th focusable (Beep, Task, Sound, Theme, Volume)
  for (let i = 0; i < 4; i++) r.tap(BUTTONS.DOWN);
  r.frames(2);
  assert.match(logs(), /ui_demo: focus 4 \(Volume\)/);
  const k0 = sliderKnob();
  r.frames(20, { buttons: BUTTONS.RIGHT });
  r.frames(30);
  const k1 = sliderKnob();
  assert.ok(k1 > k0 + 10, `slider knob moved right with the pad (${k0} -> ${k1})`);
  assert.match(logs(), /ui_demo: saved .*volume=(\d+)/);
  const vPad = Number(/volume=(\d+)/.exec(r.logs.filter((l) => l.startsWith('ui_demo: saved')).at(-1))[1]);
  assert.ok(vPad > v0, 'volume went up');

  // touch: drag the slider knob to the far left
  r.frames(1, { touch: true, tx: k1, ty: SLIDER_Y });
  r.frames(10, (i) => ({ touch: true, tx: k1 - (i + 1) * 30, ty: SLIDER_Y }));
  r.frames(30);
  const k2 = sliderKnob();
  assert.ok(k2 < k0, `slider dragged left (${k2})`);
  const vTouch = Number(/volume=(\d+)/.exec(r.logs.filter((l) => l.startsWith('ui_demo: saved')).at(-1))[1]);
  assert.equal(vTouch, 0);

  // toggle the theme with a tap: the background changes
  const bg0 = r.core.pixel(470, 310);
  r.touchTap(TOGGLE_THEME.x, TOGGLE_THEME.y);
  r.frames(3);
  assert.notDeepEqual(r.core.pixel(470, 310), bg0, 'theme toggled');

  // drag the list up: it scrolls
  const listHash = () => { let h = 0; for (let y = LIST.y; y < LIST.y + LIST.h; y += 2) for (let x = LIST.x; x < LIST.x + LIST.w; x += 2) { const c = r.core.pixel(x, y); h = (Math.imul(h, 31) + c[0] + c[1] * 3 + c[2] * 7) | 0; } return h; };
  const l0 = listHash();
  r.frames(1, { touch: true, tx: LIST.x + 60, ty: LIST.y + LIST.h - 20 });
  r.frames(12, (i) => ({ touch: true, tx: LIST.x + 60, ty: LIST.y + LIST.h - 20 - (i + 1) * 12 }));
  r.frames(40);
  assert.notEqual(listHash(), l0, 'list scrolled');
  assert.match(logs(), /ui_demo: list scroll \d+/);
  // rows are clipped to the list: the strip right above it (light theme now) is background
  const bgNow = r.core.pixel(470, 310);
  assert.equal(count(r.core, 420, 42, 48, 8, (c) => !near(c, bgNow, 4)), 0, 'list rows clipped');
  savePng(r.core, 'ui_demo_light.png');

  // run the task button with the pad and let the progress bar fill
  r.tap(BUTTONS.LEFT);
  for (let i = 0; i < 8; i++) r.tap(BUTTONS.UP);
  r.tap(BUTTONS.DOWN); // focus 1 = Run task (focus stops at the first item)
  r.tap(BUTTONS.A);
  r.frames(120);
  assert.match(logs(), /ui_demo: task done/);

  // pad in the list: select an item with A
  r.tap(BUTTONS.RIGHT);
  r.tap(BUTTONS.DOWN); r.tap(BUTTONS.DOWN);
  r.tap(BUTTONS.A);
  assert.match(logs(), /ui_demo: picked /);
  r.frames(60);
  checkHealth('ui_demo', r);

  // settings survive a restart
  const again = await run('ui_demo', { files });
  assert.ok(again.logs.some((l) => /ui_demo: settings loaded .*volume=0 .*dark=/.test(l)), again.logs.join('\n'));
});

// Layout constants mirrored from examples/ui_demo/main.cpp.
const SLIDER_Y = 222;
const TOGGLE_THEME = { x: 220, y: 182 };
const LIST = { x: 280, y: 56, w: 188, h: 214 };

// ---- starfall (the README tutorial game) ---------------------------------------------------

test('starfall: title, play, catch, game over, best score saved', async () => {
  const files = new MemoryFileStore();
  const r = await run('starfall', { files });
  r.frames(5);
  assert.ok(count(r.core, 100, 120, 280, 40, (c) => near(c, [255, 255, 0])) > 300, 'STARFALL title');
  r.tap(BUTTONS.A);
  // stars fall: yellow sprite pixels appear in the play field
  r.frames(90);
  assert.ok(count(r.core, 0, 30, 480, 250, (c) => near(c, [255, 255, 0])) > 10, 'falling stars');
  // sweep the basket across the screen with a finger: it catches some stars
  r.frames(900, (i) => ({ touch: true, tx: 24 + Math.abs((i * 9) % 864 - 432), ty: 300 }));
  // without input stars are missed: three misses end the game
  r.frames(1500);
  assert.ok(count(r.core, 60, 120, 360, 40, (c) => near(c, [255, 255, 0])) > 300, 'GAME OVER shown');
  const best = files.get('best.bin');
  assert.ok(best && new DataView(best.buffer, best.byteOffset, 4).getInt32(0, true) > 0, 'best score saved');
  checkHealth('starfall', r);
  savePng(r.core, 'starfall.png');
});
