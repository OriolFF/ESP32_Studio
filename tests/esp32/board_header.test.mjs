// hal/esp32/board_header.mjs: the generated e32_board.h matches the profile and compiles.
import assert from 'node:assert/strict';
import { execFileSync } from 'node:child_process';
import { mkdtempSync, readFileSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { dirname, join } from 'node:path';
import { test } from 'node:test';
import { fileURLToPath } from 'node:url';
import { generateBoardHeader, sanitizeAppName } from '../../hal/esp32/board_header.mjs';

const root = join(dirname(fileURLToPath(import.meta.url)), '..', '..');
const fnk = JSON.parse(readFileSync(join(root, 'boards', 'fnk0114s.json'), 'utf8'));

function defines(text) {
  const out = {};
  for (const m of text.matchAll(/^#define (\w+)\s+(.*?)(?:\s+\/\*.*\*\/)?$/gm)) out[m[1]] = m[2].trim();
  return out;
}

test('FNK0114S header carries the profile values', () => {
  const d = defines(generateBoardHeader(fnk, { appName: 'Touch Paint!' }));
  assert.equal(d.E32_BOARD_ID, '"fnk0114s"');
  assert.equal(d.E32_BOARD_NAME, '"Freenove FNK0114S"');
  assert.equal(d.E32_APP_NAME, '"touch_paint"');
  assert.equal(d.E32_SCREEN_W, '480');
  assert.equal(d.E32_SCREEN_H, '320');
  assert.equal(d.E32_DISPLAY_NATIVE_W, '320');
  assert.equal(d.E32_DISPLAY_NATIVE_H, '480');
  assert.equal(d.E32_DISPLAY_ROTATION, '1');
  assert.equal(d.E32_DISPLAY_SWAP_BYTES, '1');
  assert.equal(d.E32_DISPLAY_DMA, '1');
  assert.equal(d.E32_DISPLAY_PIN_BL, '27');
  assert.equal(d.E32_BAND_H, '16');
  assert.equal(d.E32_DRAW_LIST_BYTES, '16384');
  assert.equal(d.E32_HAS_TOUCH, '1');
  assert.equal(d.E32_TOUCH_Z_MIN, '400');
  assert.equal(d.E32_TOUCH_RAW_X_MIN, '350');
  assert.equal(d.E32_TOUCH_RAW_X_SPAN, '3304');
  assert.equal(d.E32_TOUCH_RAW_Y_MIN, '303');
  assert.equal(d.E32_TOUCH_RAW_Y_SPAN, '3458');
  assert.equal(d.E32_TOUCH_INVERT_Y, '1');
  assert.equal(d.E32_BOARD_BUTTON_COUNT, '1');
  assert.equal(d.E32_BOARD_BUTTONS, '{ {0, E32_BTN_MENU, 0, 1} }');
  assert.equal(d.E32_HAS_BLUEPAD32, '1');
  assert.equal(d.E32_BT_BLE, '0');
  assert.equal(d.E32_BT_KNOWN_PADS, '1');
  assert.equal(d.E32_HAS_AUDIO, '1');
  assert.equal(d.E32_AUDIO_PIN, '26');
  assert.equal(d.E32_AUDIO_DAC_CHANNEL, '2');
  assert.equal(d.E32_AUDIO_AMP_PIN, '4');
  assert.equal(d.E32_AUDIO_AMP_ON, '0');
  assert.equal(d.E32_AUDIO_RATE, '22050');
  assert.equal(d.E32_HAS_SD, '1');
  assert.equal(d.E32_SD_SPI_PORT, 'VSPI');
  assert.deepEqual([d.E32_SD_CS, d.E32_SD_SCLK, d.E32_SD_MISO, d.E32_SD_MOSI, d.E32_SD_HZ], ['5', '18', '19', '23', '40000000']);
  assert.equal(d.E32_SERIAL_BAUD, '115200');
});

test('a board without touch, audio, SD or Bluetooth (CYD-like) generates a usable header', () => {
  const p = structuredClone(fnk);
  Object.assign(p, { id: 'cyd', name: 'Cheap "Yellow" Display', touch: null, audio: null, sd: null, buttons: [], input: { bluepad32: false } });
  p.display = { ...p.display, width: 320, height: 240, native_width: 240, native_height: 320, swap_bytes: false, dma: false };
  const d = defines(generateBoardHeader(p));
  assert.equal(d.E32_BOARD_NAME, '"Cheap \\"Yellow\\" Display"');
  assert.equal(d.E32_APP_NAME, '"app"');
  assert.equal(d.E32_SCREEN_W, '320');
  assert.equal(d.E32_DISPLAY_SWAP_BYTES, '0');
  assert.equal(d.E32_DISPLAY_DMA, '0');
  for (const k of ['E32_HAS_TOUCH', 'E32_HAS_AUDIO', 'E32_HAS_SD', 'E32_HAS_BLUEPAD32', 'E32_BT_KNOWN_PADS', 'E32_BOARD_BUTTON_COUNT']) assert.equal(d[k], '0', k);
  assert.equal(d.E32_BOARD_BUTTONS, undefined);
});

test('app names are sanitized for the SD folder', () => {
  assert.equal(sanitizeAppName('My Game 2'), 'my_game_2');
  assert.equal(sanitizeAppName('../x'), 'x');
  assert.equal(sanitizeAppName(''), 'app');
  assert.equal(sanitizeAppName('a'.repeat(50)).length, 32);
});

test('generated header compiles with e32.h (host C++)', () => {
  const dir = mkdtempSync(join(tmpdir(), 'e32-board-h-'));
  writeFileSync(join(dir, 'e32_board.h'), generateBoardHeader(fnk, { appName: 'hello' }));
  writeFileSync(join(dir, 't.cpp'), [
    '#include "e32.h"', '#include "e32_board.h"', '#include <string.h>',
    'struct B { int pin; unsigned bit; int hi; int pull; };',
    'static const B buttons[] = E32_BOARD_BUTTONS;',
    'static_assert(E32_SCREEN_W == 480 && E32_SCREEN_H == 320, "size");',
    'static_assert(E32_BAND_H * E32_SCREEN_W * 2 * 2 == 30720, "bands");',
    'int main() { return (buttons[0].bit == E32_BTN_MENU && strcmp(E32_BOARD_ID, "fnk0114s") == 0) ? 0 : 1; }', ''].join('\n'));
  execFileSync('c++', ['-std=gnu++17', '-Wall', '-Wextra', '-Werror', '-I', join(root, 'hal', 'include'), '-I', dir, join(dir, 't.cpp'), '-o', join(dir, 't')]);
  execFileSync(join(dir, 't'));
});
