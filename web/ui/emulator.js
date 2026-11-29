// Emulator panel: wraps createEmulator() from /runtime/e32-runtime.js (server/API.md
// "Emulator runtime JS API"). Serialises create/load/destroy so board switches and hot swaps
// never overlap, handles click-to-focus, and reports when a new build's first frame is shown.
import { fmtBytes } from './dom.js';

const RUNTIME_URL = '/runtime/e32-runtime.js';

export function createEmulatorPanel({ container, hint, messageEl, statsEl, onLog, onError, onStats }) {
  let runtimeMod = null, runtimeErr = null;
  let emu = null;
  let opts = { realistic: false, overlay: false, scale: 'auto' };
  let paused = false;
  let chain = Promise.resolve();
  let lastUrl = null;
  const run = (fn) => (chain = chain.then(fn, fn));

  function message(text, err = false) {
    if (!text) { messageEl.hidden = true; return; }
    messageEl.hidden = false;
    messageEl.textContent = text;
    messageEl.classList.toggle('err', err);
  }

  async function runtime() {
    if (runtimeMod || runtimeErr) return runtimeMod;
    try {
      runtimeMod = await import(RUNTIME_URL);
      if (typeof runtimeMod.createEmulator !== 'function') throw new Error('createEmulator is not exported');
    } catch (err) {
      runtimeErr = err;
      runtimeMod = null;
      message(`Emulator runtime not available\n(${RUNTIME_URL}: ${err.message})`, true);
    }
    return runtimeMod;
  }

  // ---- focus: keys go to the emulator only while it is focused ----
  const focusTarget = () => {
    const c = container.querySelector('canvas');
    return c && c.tabIndex >= 0 ? c : container;
  };
  const updateFocus = () => {
    const on = container.contains(document.activeElement);
    container.classList.toggle('focused', on);
    hint.classList.toggle('active', on);
    hint.textContent = on ? 'Keys go to the emulator · Esc = Menu · click outside to release'
      : 'Click the screen to play · arrows, Z/X/A/S, Q/W, Enter, Shift';
  };
  container.addEventListener('mousedown', () => { setTimeout(() => { if (!container.contains(document.activeElement)) focusTarget().focus(); updateFocus(); }); });
  container.addEventListener('focusin', updateFocus);
  container.addEventListener('focusout', () => setTimeout(updateFocus));
  updateFocus();

  const nextFrame = () => new Promise((r) => requestAnimationFrame(() => requestAnimationFrame(r)));

  function fmtStats(s) {
    if (!s) return '';
    const parts = [];
    if (s.fps != null) parts.push(`${Math.round(s.fps)} fps`);
    if (s.frameMs != null) parts.push(`frame ${s.frameMs.toFixed(1)} ms`);
    if (s.spiMs != null) parts.push(`SPI ~${s.spiMs.toFixed(1)} ms`);
    if (s.heapUsed != null) {
      const over = s.heapLimit && s.heapUsed > s.heapLimit;
      parts.push(`${over ? '<span class="over">' : ''}heap ${fmtBytes(s.heapUsed)} / ${fmtBytes(s.heapLimit)}${over ? ' OVER</span>' : ''}`);
    }
    if (s.drawListBytes != null) parts.push(`draw list ${fmtBytes(s.drawListBytes)}`);
    return parts.join(' · ');
  }

  return {
    /** (Re)create the emulator for a board profile. Keeps the last loaded wasm if `reload`. */
    setBoard(board, storageKey, { reload = false } = {}) {
      return run(async () => {
        const mod = await runtime();
        if (emu) { try { emu.destroy(); } catch {} emu = null; }
        container.replaceChildren();
        if (!mod) return false;
        try {
          emu = await mod.createEmulator({
            container, board, storageKey,
            onLog: (line) => onLog?.(line),
            onStats: (s) => { statsEl.innerHTML = fmtStats(s); onStats?.(s); },
            onError: (err) => { onError?.(err); },
          });
        } catch (err) {
          emu = null;
          message(`Could not start the emulator: ${err.message || err}`, true);
          onError?.(err);
          return false;
        }
        try { emu.setRealisticSpeed(opts.realistic); emu.setOverlay(opts.overlay); emu.setScale(opts.scale); } catch (err) { console.warn(err); }
        paused = false;
        message(null);
        const fc = container.querySelector('canvas');
        if (fc && fc.tabIndex < 0 && !fc.hasAttribute('tabindex')) fc.tabIndex = 0;
        if (reload && lastUrl) {
          try { await emu.load(lastUrl); } catch (err) { onError?.(err); }
        } else {
          message('Waiting for the first build…');
        }
        return true;
      });
    },
    /** Load (or hot-swap) a build. Resolves with true once its first frame has been presented. */
    load(url) {
      return run(async () => {
        if (!emu) return false;
        try {
          await emu.load(url);
        } catch (err) {
          message(`Load failed: ${err.message || err}`, true);
          onError?.(err);
          return false;
        }
        lastUrl = url;
        message(null);
        if (paused) { try { emu.resume(); } catch {} paused = false; }
        await nextFrame();
        return true;
      });
    },
    get ready() { return !!emu; },
    get available() { return !runtimeErr; },
    get paused() { return paused; },
    togglePause() {
      if (!emu) return paused;
      paused ? emu.resume() : emu.pause();
      paused = !paused;
      return paused;
    },
    restart() { emu?.restart(); paused = false; },
    setRealistic(on) { opts.realistic = on; emu?.setRealisticSpeed(on); },
    setOverlay(on) { opts.overlay = on; emu?.setOverlay(on); },
    setScale(v) { opts.scale = v === 'auto' ? 'auto' : +v; emu?.setScale(opts.scale); },
    refit() { if (emu && opts.scale === 'auto') { try { emu.setScale('auto'); } catch {} } },
    focus() { focusTarget().focus(); updateFocus(); },
    message,
    get instance() { return emu; },
  };
}
