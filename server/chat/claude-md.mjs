// Renders server/chat/CLAUDE.template.md for one project and its board profile.
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const HERE = path.dirname(fileURLToPath(import.meta.url));
export const TEMPLATE_PATH = path.join(HERE, 'CLAUDE.template.md');
export const DEFAULT_BOARD = 'fnk0114s';

function readJson(file) {
  try { return JSON.parse(fs.readFileSync(file, 'utf8')); } catch { return null; }
}

/** Board id for a project: e32.json "board", else the default. */
export function projectBoardId(dir, fallback = DEFAULT_BOARD) {
  const cfg = readJson(path.join(dir, 'e32.json'));
  const id = cfg && typeof cfg.board === 'string' ? cfg.board : fallback;
  return /^[a-z0-9][a-z0-9_-]*$/.test(id) ? id : fallback;
}

/** Template variables derived from a board profile (see boards/schema.json). */
export function boardVars(board) {
  const d = board.display || {};
  const hal = board.hal || {};
  const w = d.width || 0, h = d.height || 0;
  const bpp = 16; // RGB565 on the wire
  const spiHz = d.spi_hz || 0;
  const frameMs = spiHz ? (w * h * bpp) / spiHz * 1000 : 0;
  const heap = board.free_heap_bytes || 0;
  const psram = !!board.psram;

  const input = [];
  if (board.touch) input.push(`${board.touch.type || 'touch'} touch panel (e32_touch)`);
  if (board.input && board.input.bluepad32) input.push('Bluetooth gamepads via Bluepad32 (e32_buttons, e32_axis)');
  if (Array.isArray(board.buttons) && board.buttons.length) {
    input.push('board buttons: ' + board.buttons.map((b) => `${b.label || 'pin ' + b.pin} = ${b.button}`).join(', '));
  }
  if (!input.length) input.push('e32_buttons only');

  const audio = board.audio && board.audio.type && board.audio.type !== 'none'
    ? `${board.audio.type.toUpperCase()} speaker${board.audio.sample_rate ? ` (${board.audio.sample_rate} Hz)` : ''}`
    : 'none (calls are safe no-ops)';
  const storage = board.sd ? `SD card (${board.sd.filesystem || 'fat'}) on the board, IndexedDB in the browser`
    : 'IndexedDB in the browser only (no SD on the board)';

  return {
    BOARD_NAME: board.name || board.id,
    BOARD_ID: board.id,
    SCREEN_W: w,
    SCREEN_H: h,
    HEAP_BYTES: heap,
    HEAP_KB: Math.round(heap / 1000),
    PSRAM: psram ? 'yes' : 'none',
    HEAP_ADVICE: psram
      ? 'Large buffers can live in PSRAM, but keep per-frame allocation at zero.'
      : 'Do not allocate a framebuffer (a full screen of RGB565 is ' +
        `${Math.round((w * h * 2) / 1024)} KB). Avoid \`malloc\`/\`new\` in \`app_frame\`; use fixed-size static arrays. Keep big constant data (images, maps) \`static const\` so it stays in flash.`,
    FRAMEBUFFER_NOTE: hal.framebuffer ? 'This board renders into a full framebuffer.' : 'The board has no framebuffer: you cannot read back pixels.',
    DRAW_LIST_BYTES: hal.draw_list_bytes || 'unknown',
    BAND_HEIGHT: hal.band_height || 'unknown',
    DISPLAY_DRIVER: d.driver || 'display',
    DISPLAY_BUS: (d.bus || 'spi').toUpperCase(),
    SPI_MHZ: spiHz ? Math.round(spiHz / 1e6) : '?',
    FRAME_MS: frameMs ? Math.round(frameMs) : '?',
    MAX_FPS: frameMs ? Math.min(60, Math.floor(1000 / frameMs)) : '?',
    MCU: (board.mcu || 'esp32').toUpperCase(),
    CPU_MHZ: board.cpu_mhz || 240,
    INPUT_SUMMARY: input.join('; '),
    AUDIO_SUMMARY: audio,
    STORAGE_SUMMARY: storage,
  };
}

function e32HPath(root, projectDir) {
  const abs = path.join(root, 'hal', 'include', 'e32.h');
  const inside = path.relative(root, projectDir);
  if (!projectDir || inside.startsWith('..') || path.isAbsolute(inside)) return abs;
  return path.relative(projectDir, abs).split(path.sep).join('/');
}

export function renderClaudeMd({ root, projectName, projectDir }) {
  const boardId = projectBoardId(projectDir);
  let board = readJson(path.join(root, 'boards', `${boardId}.json`));
  if (!board) board = readJson(path.join(root, 'boards', `${DEFAULT_BOARD}.json`)) || { id: boardId };
  const vars = {
    ...boardVars(board),
    PROJECT: projectName,
    // relative to the project folder when it is inside the repo (no machine paths in the
    // committed CLAUDE.md files), absolute otherwise
    E32_H_PATH: e32HPath(root, projectDir),
  };
  const tpl = fs.readFileSync(TEMPLATE_PATH, 'utf8');
  return tpl.replace(/\{\{([A-Z0-9_]+)\}\}/g, (m, k) => (k in vars ? String(vars[k]) : m));
}
