// e32-core.js - DOM-free core of the E32 emulator: instantiates an app.wasm built by
// hal/wasm/build_app.mjs, provides its "e32" imports, runs frames and keeps the screen as RGBA.
// Used by e32-runtime.js in the browser and directly by the Node tests.
//
//   const core = new E32Core({ board, log, files, audio, now });
//   await core.load(bytesOrModule);        // instantiates, runs app_init + first present
//   core.frame(dt, input);                 // input: {buttons, touch, tx, ty, axes:[lx,ly,rx,ry]}
//   core.rgba                              // Uint8ClampedArray(W*H*4), the logical screen
//
// The wasm side (hal/wasm/src/e32_wasm.c) documents the e32__* exports used here.

export const BUTTONS = {
  UP: 1 << 0, DOWN: 1 << 1, LEFT: 1 << 2, RIGHT: 1 << 3,
  A: 1 << 4, B: 1 << 5, X: 1 << 6, Y: 1 << 7, L: 1 << 8, R: 1 << 9,
  START: 1 << 10, SELECT: 1 << 11, MENU: 1 << 12,
};

export const CAPS = { TOUCH: 1, PAD: 2, BUTTONS: 4, AUDIO: 8, STORAGE: 16, PSRAM: 32, FRAMEBUFFER: 64 };

const STAT = {
  HEAP_USED: 0, HEAP_PEAK: 1, HEAP_LIMIT: 2, LIST_BYTES: 3, LIST_LIMIT: 4, COMMANDS: 5, DROPPED: 6,
  BANDS_SENT: 7, BANDS_TOTAL: 8, BYTES_SENT: 9, TARGET_FPS: 10, ALLOCS: 11,
};

/** Capabilities a profile gives the app (e32_has). */
export function boardCaps(board) {
  let c = 0;
  if (board.touch) c |= CAPS.TOUCH;
  if (board.input?.bluepad32 || board.input?.gamepads) c |= CAPS.PAD;
  if (Array.isArray(board.buttons) && board.buttons.length) c |= CAPS.BUTTONS;
  if (board.audio) c |= CAPS.AUDIO;
  if (board.sd || board.storage) c |= CAPS.STORAGE;
  if (board.psram) c |= CAPS.PSRAM;
  if (board.hal?.framebuffer) c |= CAPS.FRAMEBUFFER;
  return c;
}

/** RGB565 -> RGBA8888 (little-endian uint32: 0xAABBGGRR), bit-replicated like a panel shows it. */
let LUT = null;
export function rgb565Lut() {
  if (LUT) return LUT;
  LUT = new Uint32Array(65536);
  for (let c = 0; c < 65536; c++) {
    const r5 = c >> 11, g6 = (c >> 5) & 63, b5 = c & 31;
    const r = (r5 << 3) | (r5 >> 2), g = (g6 << 2) | (g6 >> 4), b = (b5 << 3) | (b5 >> 2);
    LUT[c] = (0xFF << 24) | (b << 16) | (g << 8) | r;
  }
  return LUT;
}
export function rgb565ToRgb(c) {
  const v = rgb565Lut()[c & 0xFFFF];
  return [v & 255, (v >> 8) & 255, (v >> 16) & 255];
}

/** Estimated display transfer time (ms) for `bytes` pixel bytes on this board. */
export function spiMsFor(board, bytes) {
  const d = board.display || {};
  if (d.bus_bytes_per_sec) return (bytes / d.bus_bytes_per_sec) * 1000;
  if (d.spi_hz) return (bytes * 8 / d.spi_hz) * 1000;
  return 0;
}

/** In-memory file store (the browser runtime wraps it with IndexedDB persistence). */
export class MemoryFileStore {
  constructor(limitBytes = 8 * 1024 * 1024) { this.map = new Map(); this.limit = limitBytes; }
  get(name) { return this.map.get(name); }
  total() { let t = 0; for (const v of this.map.values()) t += v.length; return t; }
  set(name, bytes) {
    const old = this.map.get(name);
    if (this.total() - (old ? old.length : 0) + bytes.length > this.limit) return false;
    this.map.set(name, bytes);
    return true;
  }
  delete(name) { return this.map.delete(name); }
}

export class ExitError extends Error {
  constructor(code) { super(`app called exit(${code})`); this.name = 'ExitError'; this.exitCode = code; }
}

const nullAudio = {
  tone() {}, toneStop() {}, play() {}, busy() { return false; }, volume() {},
};

const td = new TextDecoder();

export class E32Core {
  /**
   * @param {object} o
   * @param {object} o.board     board profile
   * @param {(line:string)=>void} [o.log]
   * @param {MemoryFileStore} [o.files]
   * @param {object} [o.audio]   {tone(f,ms), toneStop(), play(Uint8Array, rate), busy(), volume(v)}
   * @param {()=>number} [o.now] ms clock (performance.now)
   * @param {(fps:number)=>void} [o.onTargetFps]
   */
  constructor({ board, log = () => {}, files = new MemoryFileStore(), audio = nullAudio, now, onTargetFps } = {}) {
    if (!board?.display?.width || !board?.display?.height) throw new Error('board profile needs display.width/height');
    this.board = board;
    this.W = board.display.width;
    this.H = board.display.height;
    this.bandH = board.hal?.band_height || 16;
    this.listBytes = board.hal?.draw_list_bytes || 16384;
    this.heapLimit = board.free_heap_bytes || 60000;
    this.caps = boardCaps(board);
    this.log = log;
    this.files = files;
    this.audio = audio;
    this.now = now || (() => (globalThis.performance ? performance.now() : Date.now()));
    this.onTargetFps = onTargetFps || (() => {});
    this.rgba = new Uint8ClampedArray(this.W * this.H * 4);
    this.rgba32 = new Uint32Array(this.rgba.buffer);
    this.rgba32.fill(0xFF000000); // display cleared to black
    this.lut = rgb565Lut();
    this.instance = null;
    this.module = null;
    this.crashed = null;
    this.targetFps = 60;
    this.dirty = true;
    this.last = { bytesSent: 0, frameMs: 0, listBytes: 0, dropped: 0, commands: 0, bandsSent: 0 };
    this._stdout = { 1: '', 2: '' };
    this._warned = new Set();
  }

  // ---- memory helpers ---------------------------------------------------------------------
  _mem() { return this.instance.exports.memory.buffer; }
  _u8() { return new Uint8Array(this._mem()); }
  _str(ptr, len) { return td.decode(new Uint8Array(this._mem(), ptr, len)); }

  _imports(module) {
    const self = this;
    const e32 = {
      log(ptr, len) { self.log(self._str(ptr, len)); },
      now_us() { return self.now() * 1000; },
      seed() { return (Math.random() * 0x100000000) >>> 0; },
      band(y, rows, ptr) {
        const n = rows * self.W;
        const src = new Uint16Array(self._mem(), ptr, n);
        const dst = self.rgba32, lut = self.lut, off = y * self.W;
        for (let i = 0; i < n; i++) dst[off + i] = lut[src[i]];
        self.dirty = true;
      },
      set_target_fps(fps) { self.targetFps = fps; self.onTargetFps(fps); },
      file_read(np, nl, buf, max) {
        const d = self.files.get(self._str(np, nl));
        if (!d) return -1;
        const n = Math.min(d.length, max >>> 0);
        self._u8().set(d.subarray(0, n), buf);
        return n;
      },
      file_write(np, nl, data, len) {
        len >>>= 0;
        const bytes = self._u8().slice(data, data + len);
        return self.files.set(self._str(np, nl), bytes) ? len : -1;
      },
      file_size(np, nl) { const d = self.files.get(self._str(np, nl)); return d ? d.length : -1; },
      file_remove(np, nl) { return self.files.delete(self._str(np, nl)) ? 1 : 0; },
      tone(f, ms) { self.audio.tone(f >>> 0, ms >>> 0); },
      tone_stop() { self.audio.toneStop(); },
      play_samples(ptr, len, rate) { self.audio.play(self._u8().slice(ptr, ptr + (len >>> 0)), rate >>> 0); },
      audio_busy() { return self.audio.busy() ? 1 : 0; },
      set_volume(v) { self.audio.volume(v & 255); },
    };
    const wasi = {
      fd_write(fd, iovs, iovcnt, nwritten) {
        const dv = new DataView(self._mem());
        let total = 0;
        for (let i = 0; i < iovcnt; i++) {
          const p = dv.getUint32(iovs + i * 8, true), l = dv.getUint32(iovs + i * 8 + 4, true);
          self._stdio(fd, self._str(p, l));
          total += l;
        }
        dv.setUint32(nwritten, total, true);
        return 0;
      },
      proc_exit(code) { throw new ExitError(code); },
      clock_time_get(id, prec, out) {
        const dv = new DataView(self._mem());
        const ns = id === 0 ? BigInt(Date.now()) * 1000000n : BigInt(Math.round(self.now() * 1e6));
        dv.setBigUint64(out, ns, true);
        return 0;
      },
      random_get(ptr, len) {
        const u = new Uint8Array(self._mem(), ptr, len);
        for (let i = 0; i < len; i++) u[i] = (Math.random() * 256) | 0;
        return 0;
      },
      environ_sizes_get(cnt, size) { const dv = new DataView(self._mem()); dv.setUint32(cnt, 0, true); dv.setUint32(size, 0, true); return 0; },
      environ_get() { return 0; },
      args_sizes_get(cnt, size) { const dv = new DataView(self._mem()); dv.setUint32(cnt, 0, true); dv.setUint32(size, 0, true); return 0; },
      args_get() { return 0; },
    };
    const env = { emscripten_notify_memory_growth() {} };
    const known = { e32, wasi_snapshot_preview1: wasi, env };
    const imports = {};
    for (const imp of WebAssembly.Module.imports(module)) {
      imports[imp.module] ||= {};
      const fn = known[imp.module]?.[imp.name];
      if (imp.kind !== 'function') continue; // standalone modules export their own memory/table
      imports[imp.module][imp.name] = fn || ((...a) => {
        const key = `${imp.module}.${imp.name}`;
        if (!self._warned.has(key)) { self._warned.add(key); self.log(`[e32] unsupported import ${key} called (returns 0)`); }
        return imp.module === 'wasi_snapshot_preview1' ? 52 /* ENOSYS */ : 0;
      });
    }
    return imports;
  }

  _stdio(fd, text) {
    const buf = (this._stdout[fd] || '') + text;
    const lines = buf.split('\n');
    this._stdout[fd] = lines.pop();
    for (const l of lines) this.log(l);
  }

  /** Instantiate a new app (Uint8Array/ArrayBuffer/WebAssembly.Module), replacing any current one. */
  async load(src) {
    const module = src instanceof WebAssembly.Module ? src : await WebAssembly.compile(src);
    const exp = WebAssembly.Module.exports(module).map((e) => e.name);
    for (const need of ['e32__setup', 'e32__frame', 'e32__init', 'memory']) {
      if (!exp.includes(need)) throw new Error(`not an E32 app.wasm (missing export ${need}); build it with hal/wasm/build_app.mjs`);
    }
    const prev = { instance: this.instance, module: this.module };
    this._warned = new Set();
    this._stdout = { 1: '', 2: '' };
    const instance = await WebAssembly.instantiate(module, this._imports(module));
    this.instance = instance;
    this.module = module;
    this.crashed = null;
    this.targetFps = 60;
    try {
      const e = instance.exports;
      e._initialize?.();
      if (e.e32__setup(this.W, this.H, this.bandH, this.listBytes, this.heapLimit >>> 0, this.caps) !== 0) throw new Error('e32__setup failed');
      this._setName(0, this.board.name || '');
      this._setName(1, this.board.id || '');
      e.e32__input(0, 0, 0, 0, 0, 0, 0, 0);
      const t = this.now();
      e.e32__init();
      this._collect(this.now() - t);
    } catch (err) {
      this.instance = prev.instance; // keep the old app running if the new one dies in init
      this.module = prev.module;
      throw this._wrap(err, 'app_init');
    }
    return this;
  }

  /** Re-instantiate the current module (fresh state). */
  restart() { if (!this.module) throw new Error('nothing loaded'); return this.load(this.module); }

  _setName(kind, s) {
    const e = this.instance.exports;
    const p = e.e32__scratch();
    const bytes = new TextEncoder().encode(s).subarray(0, 255);
    const u = this._u8();
    u.set(bytes, p);
    u[p + bytes.length] = 0;
    e.e32__set_name(kind);
  }

  setSkipUnchangedBands(on) { this.instance?.exports.e32__set_option(0, on ? 1 : 0); }

  _wrap(err, where) {
    if (err instanceof ExitError) return err;
    const e = err instanceof Error ? err : new Error(String(err));
    e.message = `app crashed in ${where}: ${e.message}`;
    return e;
  }

  _collect(frameMs) {
    const s = this.instance.exports.e32__stat;
    this.last = {
      frameMs,
      bytesSent: s(STAT.BYTES_SENT) >>> 0,
      bandsSent: s(STAT.BANDS_SENT) >>> 0,
      bandsTotal: s(STAT.BANDS_TOTAL) >>> 0,
      listBytes: s(STAT.LIST_BYTES) >>> 0,
      listLimit: s(STAT.LIST_LIMIT) >>> 0,
      commands: s(STAT.COMMANDS) >>> 0,
      dropped: s(STAT.DROPPED) >>> 0,
      heapUsed: s(STAT.HEAP_USED) >>> 0,
      heapPeak: s(STAT.HEAP_PEAK) >>> 0,
      heapLimit: s(STAT.HEAP_LIMIT) >>> 0,
      targetFps: s(STAT.TARGET_FPS) >>> 0,
    };
    this.last.spiMs = spiMsFor(this.board, this.last.bytesSent);
  }

  /** Run one app_frame + present. Returns the frame stats. Throws (and marks crashed) on a trap. */
  frame(dt, input = {}) {
    if (!this.instance) throw new Error('nothing loaded');
    if (this.crashed) throw this.crashed;
    const e = this.instance.exports;
    const ax = input.axes || [0, 0, 0, 0];
    e.e32__input((input.buttons || 0) >>> 0, input.touch ? 1 : 0, input.tx | 0, input.ty | 0, ax[0] | 0, ax[1] | 0, ax[2] | 0, ax[3] | 0);
    const t = this.now();
    try {
      e.e32__frame(Math.max(0, Math.round(dt)) >>> 0);
    } catch (err) {
      this.crashed = this._wrap(err, 'app_frame');
      throw this.crashed;
    }
    this._collect(this.now() - t);
    return this.last;
  }

  /** Copy of the logical screen as {width, height, data}. */
  snapshot() { return { width: this.W, height: this.H, data: new Uint8ClampedArray(this.rgba) }; }

  pixel(x, y) { const i = (y * this.W + x) * 4; return [this.rgba[i], this.rgba[i + 1], this.rgba[i + 2]]; }
}
