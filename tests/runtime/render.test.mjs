import { test } from 'node:test';
import assert from 'node:assert/strict';
import path from 'node:path';
import { start, build, board, rgb, C, REPO } from './helpers.mjs';
import { E32Core } from '../../runtime/e32-core.js';

const HELLO = path.join(REPO, 'examples', 'hello');
const near = (a, b) => a.every((v, i) => Math.abs(v - b[i]) <= 1);

test('hello: background, text, ball, log line', async () => {
  const { core, logs } = await start(HELLO);
  assert.deepEqual(logs, ['hello on Freenove FNK0114S (480x320), free heap 60000']);
  core.frame(0);
  const bg = [16, 24, 49]; // E32_RGB(16, 24, 48) as the panel shows RGB565
  assert.deepEqual(core.pixel(0, 0), bg);
  assert.deepEqual(core.pixel(479, 319), bg);
  // "Hello, esp32_dev!" at (8, 8) scale 2: 'H' column 0 is lit on rows 0..6
  assert.deepEqual(core.pixel(8, 8), rgb(C.WHITE));
  assert.deepEqual(core.pixel(9, 21), rgb(C.WHITE));
  assert.deepEqual(core.pixel(8, 22), bg); // spacing row
  let white = 0;
  for (let y = 8; y < 24; y++) for (let x = 8; x < 8 + 18 * 12; x++) if (core.pixel(x, y)[0] === 255 && core.pixel(x, y)[2] === 255) white++;
  assert.ok(white > 300 && white < 1500, `white text pixels: ${white}`);
  // red ball r=14 at the centre (dt 0: it has not moved)
  assert.deepEqual(core.pixel(240, 160), rgb(C.RED));
  assert.deepEqual(core.pixel(254, 160), rgb(C.RED));
  assert.deepEqual(core.pixel(255, 160), bg);
  let yellow = 0;
  for (let y = 140; y < 180; y++) for (let x = 220; x < 260; x++) if (near(core.pixel(x, y), rgb(C.RED))) yellow++;
  assert.ok(Math.abs(yellow - Math.PI * 14.5 * 14.5) < 40, `ball area ${yellow}`);
  assert.equal(core.last.bytesSent, 480 * 320 * 2);
  assert.ok(Math.abs(core.last.spiMs - 30.72) < 0.01);
  // the ball moves: only the bands it touches are re-sent
  core.frame(16);
  assert.ok(core.last.bytesSent > 0 && core.last.bytesSent <= 3 * 480 * 16 * 2, `bytes ${core.last.bytesSent}`);
});

test('shapes: every primitive lands on the expected pixels', async () => {
  const { core } = await start('shapes');
  core.frame(0);
  const P = (x, y) => core.pixel(x, y);
  const is = (x, y, c, msg) => assert.deepEqual(P(x, y), rgb(c), msg || `(${x},${y})`);
  const BG = C.DARKGRAY;
  is(5, 5, BG);
  is(10, 10, C.RED); is(29, 39, C.RED); is(30, 10, BG); is(29, 40, BG);
  is(40, 10, C.GREEN); is(59, 10, C.GREEN); is(40, 39, C.GREEN); is(59, 39, C.GREEN); is(50, 10, C.GREEN); is(50, 25, BG);
  is(70, 10, C.BLUE); is(85, 25, C.BLUE); is(100, 40, C.BLUE); is(101, 40, BG);
  is(0, 50, C.YELLOW); is(479, 51, C.YELLOW);
  is(150, 30, C.CYAN); is(150, 10, C.CYAN); is(170, 30, C.CYAN); is(171, 30, BG); is(150, 9, BG);
  is(200, 10, C.MAGENTA); is(220, 30, C.MAGENTA); is(180, 30, C.MAGENTA); is(200, 30, BG); is(200, 50, C.MAGENTA);
  // text scale 3 with blue background, two lines
  is(250, 12, C.WHITE); is(250 + 15, 12, C.BLUE); is(250, 36, C.WHITE); is(250 + 3, 39, C.BLUE); // "T" column 1, glyph row 1 (Adafruit glcd font: serifs only in columns 0 and 4)
  is(250 + 6 * 3 * 4 - 1, 12 + 47, C.BLUE); // last cell of line 2 ("Test?" is 5 chars: still inside)
  // non-printable -> '?', transparent background
  is(250, 71, C.WHITE); is(250, 70, BG);
  // PAL4 with transparency, then flipped X+Y
  is(10, 60, C.RED); is(11, 60, C.GREEN); is(12, 60, C.BLUE); is(13, 60, BG);
  is(10, 61, BG); is(11, 61, C.BLUE); is(12, 61, C.GREEN); is(13, 61, C.RED);
  is(20, 60, C.RED); is(23, 60, BG); is(20, 61, BG); is(23, 61, C.RED);
  // RGB565 region and left clipping
  is(30, 60, C.GREEN); is(30, 61, C.MAGENTA);
  is(0, 70, C.GREEN); is(0, 71, C.MAGENTA); is(1, 70, BG);
  // tilemap
  is(40, 60, C.RED); is(41, 61, C.RED); is(42, 60, C.GREEN); is(43, 61, C.GREEN); is(40, 62, BG); is(42, 62, C.GREEN);
  // clip
  is(300, 101, C.ORANGE); is(348, 149, C.ORANGE); is(299, 120, BG); is(350, 120, BG); is(320, 150, BG);
  is(300, 100, C.BLACK); is(349, 101, C.ORANGE); is(349, 149, C.BLACK); is(340, 140, C.BLACK); is(360, 160, BG);
  is(479, 319, C.WHITE);
});

test('band height and band skipping do not change the image', async () => {
  const bytes = await build('shapes');
  const render = async (bandH, skip) => {
    const b = board();
    b.hal.band_height = bandH;
    const core = new E32Core({ board: b });
    await core.load(bytes);
    if (!skip) core.setSkipUnchangedBands(false);
    core.frame(0);
    core.frame(16);
    return { px: Buffer.from(core.rgba), last: core.last };
  };
  const ref = await render(320, false);
  for (const bh of [1, 7, 16, 33]) {
    const r = await render(bh, true);
    assert.ok(r.px.equals(ref.px), `band_height ${bh} differs`);
    assert.equal(r.last.bytesSent, 0, 'identical second frame sends nothing');
  }
  assert.equal(ref.last.bytesSent, 480 * 320 * 2, 'skip off: every band sent');
});

test('draw list overflow drops the rest of the frame and warns once per frame', async () => {
  const { core, logs } = await start('overflow');
  core.frame(0);
  assert.equal(core.last.commands, 1024); // 16-byte fill commands in a 16384-byte list
  assert.equal(core.last.dropped, 4000 - 1024);
  assert.equal(core.last.listBytes, 16384);
  assert.deepEqual(core.pixel(0, 0), rgb(C.WHITE));
  assert.deepEqual(core.pixel(3999 % 480, Math.floor(3999 / 480) * 2), rgb(C.BLACK));
  core.frame(16);
  const warns = logs.filter((l) => l.includes('draw list overflow'));
  assert.equal(warns.length, 2);
  assert.match(warns[0], /^\[e32\] draw list overflow: 2976 commands dropped this frame \(draw_list_bytes = 16384\)/);
});

test('malloc is tracked against free_heap_bytes with a warning', async () => {
  const { core, logs } = await start('heap');
  core.frame(0);
  const val = (k) => +logs.find((l) => l.startsWith(`${k}=`)).slice(k.length + 1);
  assert.equal(val('free0'), 60000);
  assert.ok(val('free1') <= 40000 && val('free1') > 39900, logs.join('\n'));
  assert.equal(val('free2'), 0);
  assert.equal(val('free3'), 60000);
  const w = logs.filter((l) => l.startsWith('[e32] heap budget exceeded'));
  assert.equal(w.length, 1, logs.join('\n'));
  assert.match(w[0], /Freenove FNK0114S has only 60000 bytes/);
  assert.equal(core.last.heapUsed, 0);
  assert.ok(core.last.heapPeak > 60000);
});
