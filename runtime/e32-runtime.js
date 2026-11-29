// e32-runtime.js - the E32 browser emulator (see server/API.md, "Emulator runtime JS API").
//
//   import { createEmulator } from '/runtime/e32-runtime.js';
//   const emu = await createEmulator({ container, board, storageKey, onLog, onStats, onError });
//   await emu.load(urlOrArrayBuffer);   // starts the app; when already running, hot-swaps in place
//
// The wasm side runs the draw list + band renderer (hal/wasm); this module turns bands into
// canvas pixels, feeds input, plays audio, persists files in IndexedDB and paces frames.

import { E32Core, BUTTONS, MemoryFileStore, spiMsFor } from './e32-core.js';

export { BUTTONS };

const KEYMAP = {
  ArrowUp: BUTTONS.UP, ArrowDown: BUTTONS.DOWN, ArrowLeft: BUTTONS.LEFT, ArrowRight: BUTTONS.RIGHT,
  KeyZ: BUTTONS.A, KeyX: BUTTONS.B, KeyA: BUTTONS.X, KeyS: BUTTONS.Y,
  KeyQ: BUTTONS.L, KeyW: BUTTONS.R,
  Enter: BUTTONS.START, NumpadEnter: BUTTONS.START,
  ShiftLeft: BUTTONS.SELECT, ShiftRight: BUTTONS.SELECT,
  Escape: BUTTONS.MENU,
};

// Gamepad API "standard" mapping -> e32 buttons
const PAD_BUTTONS = [
  [0, BUTTONS.A], [1, BUTTONS.B], [2, BUTTONS.X], [3, BUTTONS.Y],
  [4, BUTTONS.L], [5, BUTTONS.R], [8, BUTTONS.SELECT], [9, BUTTONS.START],
  [12, BUTTONS.UP], [13, BUTTONS.DOWN], [14, BUTTONS.LEFT], [15, BUTTONS.RIGHT], [16, BUTTONS.MENU],
];

// ------------------------------------------------------------------------------------------
// IndexedDB-backed file store: synchronous in-memory mirror, persisted asynchronously.

const DB_NAME = 'esp32_dev-files';
const STORE = 'files';

function openDb() {
  return new Promise((resolve) => {
    if (typeof indexedDB === 'undefined') return resolve(null);
    let req;
    try { req = indexedDB.open(DB_NAME, 1); } catch { return resolve(null); }
    req.onupgradeneeded = () => req.result.createObjectStore(STORE);
    req.onsuccess = () => resolve(req.result);
    req.onerror = () => resolve(null);
    req.onblocked = () => resolve(null);
  });
}

class IdbFileStore extends MemoryFileStore {
  constructor(namespace, warn) { super(); this.ns = namespace; this.db = null; this.warn = warn; this.pending = new Set(); }
  async open() {
    this.db = await openDb();
    if (!this.db) { this.warn('[e32] IndexedDB unavailable: files live in memory only'); return; }
    const prefix = `${this.ns}/`;
    await new Promise((resolve) => {
      const tx = this.db.transaction(STORE, 'readonly');
      const range = IDBKeyRange.bound(prefix, `${prefix}￿`);
      const req = tx.objectStore(STORE).openCursor(range);
      req.onsuccess = () => {
        const cur = req.result;
        if (!cur) return resolve();
        this.map.set(String(cur.key).slice(prefix.length), new Uint8Array(cur.value));
        cur.continue();
      };
      req.onerror = () => resolve();
    });
  }
  _persist(op, name, value) {
    if (!this.db) return;
    const p = new Promise((resolve) => {
      try {
        const tx = this.db.transaction(STORE, 'readwrite');
        const st = tx.objectStore(STORE);
        if (op === 'put') st.put(value, `${this.ns}/${name}`); else st.delete(`${this.ns}/${name}`);
        tx.oncomplete = () => resolve();
        tx.onerror = () => { this.warn(`[e32] could not persist file ${name}: ${tx.error}`); resolve(); };
      } catch (e) { this.warn(`[e32] could not persist file ${name}: ${e.message}`); resolve(); }
    });
    this.pending.add(p);
    p.then(() => this.pending.delete(p));
  }
  set(name, bytes) {
    if (!super.set(name, bytes)) return false;
    this._persist('put', name, bytes);
    return true;
  }
  delete(name) {
    const had = super.delete(name);
    if (had) this._persist('delete', name);
    return had;
  }
  async flush() { await Promise.all([...this.pending]); }
  close() { try { this.db?.close(); } catch { /* ignore */ } }
}

// ------------------------------------------------------------------------------------------
// WebAudio: one square-wave tone channel + one 8-bit sample channel.

class WebAudioOut {
  constructor(enabled) {
    this.enabled = enabled;
    this.ctx = null;
    this.vol = 128;
    this.toneUntil = 0;   // performance.now() ms; Infinity for "until stopped"
    this.sampleUntil = 0;
    this.osc = null;
    this.src = null;
  }
  _ctx() {
    if (!this.enabled) return null;
    if (!this.ctx) {
      const AC = globalThis.AudioContext || globalThis.webkitAudioContext;
      if (!AC) { this.enabled = false; return null; }
      this.ctx = new AC();
      this.master = this.ctx.createGain();
      this.master.connect(this.ctx.destination);
      this._applyVolume();
    }
    if (this.ctx.state === 'suspended') this.ctx.resume().catch(() => {});
    return this.ctx;
  }
  unlock() { if (this.ctx?.state === 'suspended') this.ctx.resume().catch(() => {}); }
  _applyVolume() { if (this.master) this.master.gain.value = (this.vol / 255) * 0.25; }
  tone(freq, ms) {
    this.toneStop();
    this.toneUntil = ms ? performance.now() + ms : Infinity;
    const ctx = this._ctx();
    if (!ctx || !freq) return;
    const osc = ctx.createOscillator();
    osc.type = 'square';
    osc.frequency.value = Math.min(Math.max(freq, 1), 20000);
    osc.connect(this.master);
    osc.start();
    if (ms) osc.stop(ctx.currentTime + ms / 1000);
    this.osc = osc;
  }
  toneStop() {
    this.toneUntil = 0;
    if (this.osc) { try { this.osc.stop(); } catch { /* already stopped */ } this.osc.disconnect(); this.osc = null; }
  }
  play(pcm, rate) {
    if (this.src) { try { this.src.stop(); } catch { /* */ } this.src.disconnect(); this.src = null; }
    this.sampleUntil = performance.now() + (pcm.length / rate) * 1000;
    const ctx = this._ctx();
    if (!ctx) return;
    let buf;
    try { buf = ctx.createBuffer(1, pcm.length, rate); } catch { return; }
    const ch = buf.getChannelData(0);
    for (let i = 0; i < pcm.length; i++) ch[i] = (pcm[i] - 128) / 128;
    const src = ctx.createBufferSource();
    src.buffer = buf;
    src.connect(this.master);
    src.start();
    this.src = src;
  }
  busy() { const t = performance.now(); return t < this.toneUntil || t < this.sampleUntil; }
  volume(v) { this.vol = v; this._applyVolume(); }
  stopAll() { this.toneStop(); this.play(new Uint8Array(0), 8000); this.sampleUntil = 0; }
  close() { this.stopAll(); try { this.ctx?.close(); } catch { /* */ } this.ctx = null; }
}

// ------------------------------------------------------------------------------------------

/**
 * Create an emulator inside `container`. See server/API.md for the contract.
 */
export async function createEmulator({
  container, board, storageKey = 'default',
  onLog = () => {}, onStats = () => {}, onError = () => {},
} = {}) {
  if (!container) throw new Error('createEmulator: container is required');
  if (!board?.display) throw new Error('createEmulator: board profile is required');
  const W = board.display.width, H = board.display.height;
  const log = (line) => { try { onLog(line); } catch (e) { console.error(e); } };

  // ---- DOM ------------------------------------------------------------------------------
  const wrap = document.createElement('div');
  wrap.className = 'e32-emu';
  wrap.style.cssText = 'position:relative;display:inline-block;line-height:0;outline:none;';
  const canvas = document.createElement('canvas');
  canvas.width = W;
  canvas.height = H;
  canvas.tabIndex = 0;
  canvas.setAttribute('aria-label', `${board.name || board.id} screen`);
  canvas.style.cssText = 'image-rendering:crisp-edges;image-rendering:pixelated;display:block;outline:none;touch-action:none;background:#000;';
  const overlay = document.createElement('div');
  overlay.className = 'e32-emu-overlay';
  overlay.style.cssText = 'position:absolute;left:4px;top:4px;padding:3px 6px;font:11px/1.35 ui-monospace,Menlo,monospace;' +
    'color:#e8ffe8;background:rgba(0,0,0,.6);border-radius:3px;pointer-events:none;white-space:pre;display:none;';
  wrap.append(canvas, overlay);
  container.append(wrap);
  const g2d = canvas.getContext('2d', { alpha: false });
  const image = new ImageData(W, H);

  // ---- state ------------------------------------------------------------------------------
  const files = new IdbFileStore(storageKey, log);
  await files.open();
  const audio = new WebAudioOut(!!board.audio);
  let targetFps = 60;
  const core = new E32Core({ board, log, files, audio, onTargetFps: (f) => { targetFps = f; } });

  let running = false, paused = false, destroyed = false;
  let realistic = false, overlayOn = false, scale = 'auto';
  let rafId = 0, lastFrameT = -1, firstFrame = true, dtCarry = 0;
  const keys = new Set();
  let keyMask = 0;
  const injected = []; // {mask, until}
  let touch = { down: false, x: 0, y: 0 };
  let padAxes = [0, 0, 0, 0];
  // stats
  let statT0 = performance.now(), statFrames = 0, frameMsAcc = 0, spiMsAcc = 0;
  let lastStats = { fps: 0, frameMs: 0, spiMs: 0, heapUsed: 0, heapLimit: board.free_heap_bytes || 0, drawListBytes: 0 };

  // ---- scaling ----------------------------------------------------------------------------
  function applyScale() {
    let s = scale;
    if (s === 'auto') {
      const cw = container.clientWidth || W, ch = container.clientHeight || 0;
      // Whole-number scales keep pixels crisp; below 1x shrink to fit instead of cropping.
      const fit = Math.min(cw / W, ch > 0 ? ch / H : Infinity);
      s = fit >= 1 ? Math.floor(fit) : Math.max(0.1, fit);
    }
    canvas.style.width = `${W * s}px`;
    canvas.style.height = `${H * s}px`;
  }
  const ro = typeof ResizeObserver !== 'undefined' ? new ResizeObserver(() => applyScale()) : null;
  ro?.observe(container);
  applyScale();

  // ---- input ------------------------------------------------------------------------------
  const recomputeKeys = () => { keyMask = 0; for (const k of keys) keyMask |= KEYMAP[k] || 0; };
  const onKeyDown = (e) => {
    if (!(e.code in KEYMAP)) return;
    if (e.ctrlKey || e.metaKey || e.altKey) return;
    e.preventDefault();
    keys.add(e.code);
    recomputeKeys();
    audio.unlock();
  };
  const onKeyUp = (e) => {
    if (!(e.code in KEYMAP)) return;
    e.preventDefault();
    keys.delete(e.code);
    recomputeKeys();
  };
  const onBlur = () => { keys.clear(); keyMask = 0; touch.down = false; };
  // The runtime only grabs keys while the canvas (or its container) has focus: the listeners
  // are on the container, so they only see key events targeted inside it.
  container.addEventListener('keydown', onKeyDown);
  container.addEventListener('keyup', onKeyUp);
  container.addEventListener('focusout', onBlur);
  window.addEventListener('blur', onBlur);

  const toScreen = (e) => {
    const r = canvas.getBoundingClientRect();
    const x = Math.floor(((e.clientX - r.left) / r.width) * W);
    const y = Math.floor(((e.clientY - r.top) / r.height) * H);
    return { x: Math.min(W - 1, Math.max(0, x)), y: Math.min(H - 1, Math.max(0, y)) };
  };
  const onPointerDown = (e) => {
    canvas.focus({ preventScroll: true });
    audio.unlock();
    if (e.button !== 0) return;
    try { canvas.setPointerCapture(e.pointerId); } catch { /* */ }
    touch = { down: true, ...toScreen(e) };
    e.preventDefault();
  };
  const onPointerMove = (e) => { if (touch.down) touch = { down: true, ...toScreen(e) }; };
  const onPointerUp = () => { touch.down = false; };
  canvas.addEventListener('pointerdown', onPointerDown);
  canvas.addEventListener('pointermove', onPointerMove);
  canvas.addEventListener('pointerup', onPointerUp);
  canvas.addEventListener('pointercancel', onPointerUp);
  canvas.addEventListener('contextmenu', (e) => e.preventDefault());

  function pollPads() {
    let mask = 0;
    const axes = [0, 0, 0, 0];
    const pads = typeof navigator !== 'undefined' && navigator.getGamepads ? navigator.getGamepads() : [];
    for (const p of pads || []) {
      if (!p || !p.connected) continue;
      for (const [i, bit] of PAD_BUTTONS) if (p.buttons[i]?.pressed) mask |= bit;
      const a = p.axes || [];
      for (let i = 0; i < 4; i++) {
        const v = a[i] || 0;
        if (Math.abs(v) > Math.abs(axes[i] / 512)) axes[i] = Math.max(-512, Math.min(511, Math.round(v * 512)));
      }
      if ((a[0] || 0) < -0.5) mask |= BUTTONS.LEFT;
      if ((a[0] || 0) > 0.5) mask |= BUTTONS.RIGHT;
      if ((a[1] || 0) < -0.5) mask |= BUTTONS.UP;
      if ((a[1] || 0) > 0.5) mask |= BUTTONS.DOWN;
    }
    // small dead zone so a resting stick reads 0
    for (let i = 0; i < 4; i++) if (Math.abs(axes[i]) < 40) axes[i] = 0;
    padAxes = axes;
    return mask;
  }

  function currentButtons(now) {
    let m = keyMask | pollPads();
    for (let i = injected.length - 1; i >= 0; i--) {
      if (now >= injected[i].until) injected.splice(i, 1);
      else m |= injected[i].mask;
    }
    return m;
  }

  // ---- frame loop -------------------------------------------------------------------------
  function blit() {
    if (!core.dirty) return;
    image.data.set(core.rgba);
    g2d.putImageData(image, 0, 0);
    core.dirty = false;
  }

  function fail(err) {
    running = false;
    const e = err instanceof Error ? err : new Error(String(err));
    log(`[e32] ${e.message}`);
    try { onError(e); } catch (x) { console.error(x); }
  }

  function tick(now) {
    rafId = requestAnimationFrame(tick);
    if (!running || paused || !core.instance) return;
    let interval = 1000 / targetFps;
    if (realistic) interval = Math.max(interval, core.last.spiMs || 0);
    if (!firstFrame && now - lastFrameT < interval - 1) return;
    // dt_ms is an integer: carry the fraction so the app's clock does not drift
    const dt = firstFrame ? 0 : now - lastFrameT + dtCarry;
    const dtMs = Math.floor(dt);
    dtCarry = firstFrame ? 0 : dt - dtMs;
    lastFrameT = now;
    firstFrame = false;
    try {
      core.frame(dtMs, { buttons: currentButtons(now), touch: touch.down, tx: touch.x, ty: touch.y, axes: padAxes });
    } catch (err) {
      blit();
      fail(err);
      return;
    }
    blit();
    statFrames++;
    frameMsAcc += core.last.frameMs;
    spiMsAcc += core.last.spiMs;
    const el = now - statT0;
    if (el >= 250) {
      lastStats = {
        fps: Math.round((statFrames * 1000 / el) * 10) / 10,
        frameMs: Math.round((frameMsAcc / statFrames) * 100) / 100,
        spiMs: Math.round((spiMsAcc / statFrames) * 100) / 100,
        heapUsed: core.last.heapUsed,
        heapLimit: core.last.heapLimit,
        drawListBytes: core.last.listBytes,
      };
      statT0 = now; statFrames = 0; frameMsAcc = 0; spiMsAcc = 0;
      try { onStats(lastStats); } catch (x) { console.error(x); }
      if (overlayOn) drawOverlay();
    }
  }

  function drawOverlay() {
    const s = lastStats;
    const listMax = board.hal?.draw_list_bytes || 0;
    overlay.textContent =
      `${s.fps.toFixed(1)} fps${realistic ? ' (realistic)' : ''}  cpu ${s.frameMs.toFixed(2)} ms\n` +
      `spi ~${s.spiMs.toFixed(1)} ms/frame\n` +
      `heap ${s.heapUsed}/${s.heapLimit} B${s.heapUsed > s.heapLimit ? '  OVER' : ''}\n` +
      `list ${s.drawListBytes}/${listMax} B`;
  }

  rafId = requestAnimationFrame(tick);

  // ---- public API -------------------------------------------------------------------------
  let lastSource = null;
  const emu = {
    canvas,
    core,
    board,
    async load(src) {
      let bytes = src;
      if (typeof src === 'string' || src instanceof URL) {
        const res = await fetch(src, { cache: 'no-store' });
        if (!res.ok) { const e = new Error(`could not fetch ${src}: HTTP ${res.status}`); fail(e); throw e; }
        bytes = await res.arrayBuffer();
      }
      let module;
      try { module = await WebAssembly.compile(bytes); } catch (err) { fail(err); throw err; }
      const swapping = running;
      audio.stopAll();
      try {
        await core.load(module);
      } catch (err) {
        // the previous app (if any) keeps running
        const e = err instanceof Error ? err : new Error(String(err));
        log(`[e32] ${e.message}`);
        try { onError(e); } catch (x) { console.error(x); }
        if (!core.instance || core.crashed) running = false;
        throw e;
      }
      lastSource = module;
      targetFps = 60;
      firstFrame = true;
      running = true;
      blit();
      if (swapping) log('[e32] hot-swapped app.wasm');
      return emu;
    },
    pause() { paused = true; },
    resume() { if (paused) { paused = false; firstFrame = true; } },
    async restart() {
      if (!lastSource) return emu;
      return emu.load(lastSource);
    },
    setRealisticSpeed(on) { realistic = !!on; },
    setScale(s) { scale = s === 'auto' ? 'auto' : Math.max(1, Math.floor(Number(s)) || 1); applyScale(); },
    setOverlay(on) { overlayOn = !!on; overlay.style.display = overlayOn ? 'block' : 'none'; if (overlayOn) drawOverlay(); },
    screenshot() { return new ImageData(new Uint8ClampedArray(core.rgba), W, H); },
    pressButtons(mask, ms = 100) { injected.push({ mask: mask >>> 0, until: performance.now() + ms }); },
    stats() { return { ...lastStats }; },
    get running() { return running && !paused; },
    estimateSpiMs(bytes = W * H * 2) { return spiMsFor(board, bytes); },
    async flushFiles() { await files.flush(); },
    destroy() {
      if (destroyed) return;
      destroyed = true;
      running = false;
      cancelAnimationFrame(rafId);
      ro?.disconnect();
      container.removeEventListener('keydown', onKeyDown);
      container.removeEventListener('keyup', onKeyUp);
      container.removeEventListener('focusout', onBlur);
      window.removeEventListener('blur', onBlur);
      audio.close();
      files.flush().finally(() => files.close());
      wrap.remove();
    },
  };
  return emu;
}
