// DEV ONLY: stand-in for /runtime/e32-runtime.js with the same API (server/API.md "Emulator
// runtime JS API"). Served by web/dev/mock-server.mjs when the real runtime is absent. It
// "runs" the JSON scene the mock build writes as app.wasm: background, texts, bouncing ball.
export async function createEmulator({ container, board, storageKey, onLog = () => {}, onStats = () => {}, onError = () => {} }) {
  const W = board?.display?.width || 480, H = board?.display?.height || 320;
  const canvas = document.createElement('canvas');
  canvas.width = W; canvas.height = H; canvas.tabIndex = 0;
  canvas.style.imageRendering = 'pixelated';
  container.append(canvas);
  const ctx = canvas.getContext('2d');
  let scene = null, raf = 0, paused = false, overlay = false, realistic = false, scale = 'auto';
  let ball = null, last = 0, frames = 0, fpsT = 0, fps = 0, keys = 0, injected = 0, injectUntil = 0, touch = null;
  const KEYS = { ArrowUp: 1 << 8, ArrowDown: 1 << 9, ArrowLeft: 1 << 10, ArrowRight: 1 << 11, KeyZ: 1 };

  const applyScale = () => {
    let s = scale;
    if (s === 'auto') {
      const r = container.getBoundingClientRect();
      s = Math.max(1, Math.floor(Math.min((r.width || W) / W, (r.height || H) / H)));
    }
    canvas.style.width = `${W * s}px`; canvas.style.height = `${H * s}px`;
  };
  const ro = new ResizeObserver(applyScale); ro.observe(container);
  const kd = (e) => { if (KEYS[e.code]) { keys |= KEYS[e.code]; e.preventDefault(); } };
  const ku = (e) => { if (KEYS[e.code]) keys &= ~KEYS[e.code]; };
  canvas.addEventListener('keydown', kd); canvas.addEventListener('keyup', ku);
  canvas.addEventListener('mousedown', (e) => { const r = canvas.getBoundingClientRect(); touch = [(e.clientX - r.left) * W / r.width, (e.clientY - r.top) * H / r.height]; });
  window.addEventListener('mouseup', () => { touch = null; });

  const rgb = (c) => `rgb(${c[0]},${c[1]},${c[2]})`;
  function frame(t) {
    raf = requestAnimationFrame(frame);
    if (paused || !scene) return;
    const dt = last ? Math.min(100, t - last) / 1000 : 0; last = t;
    const b = keys | (performance.now() < injectUntil ? injected : 0);
    if (b & KEYS.ArrowLeft) ball.vx -= 200 * dt; if (b & KEYS.ArrowRight) ball.vx += 200 * dt;
    if (b & KEYS.ArrowUp) ball.vy -= 200 * dt; if (b & KEYS.ArrowDown) ball.vy += 200 * dt;
    if (touch) { ball.x = touch[0]; ball.y = touch[1]; }
    ball.x += ball.vx * dt; ball.y += ball.vy * dt;
    const R = ball.r;
    if (ball.x < R) { ball.x = R; ball.vx = -ball.vx; } if (ball.x > W - R) { ball.x = W - R; ball.vx = -ball.vx; }
    if (ball.y < R) { ball.y = R; ball.vy = -ball.vy; } if (ball.y > H - R) { ball.y = H - R; ball.vy = -ball.vy; }
    ctx.fillStyle = rgb(scene.clear); ctx.fillRect(0, 0, W, H);
    for (const tx of scene.texts) {
      ctx.fillStyle = rgb(tx.color); ctx.font = `${8 * tx.scale}px monospace`; ctx.textBaseline = 'top';
      ctx.fillText(tx.text, tx.x, tx.y);
    }
    ctx.fillStyle = rgb(scene.ball.color); ctx.beginPath(); ctx.arc(ball.x, ball.y, R, 0, Math.PI * 2); ctx.fill();
    ctx.fillStyle = '#ff0'; ctx.font = '10px monospace'; ctx.fillText(`FAKE RUNTIME build #${scene.buildId}`, 4, H - 12);
    if (overlay) { ctx.fillStyle = '#0008'; ctx.fillRect(W - 90, 0, 90, 16); ctx.fillStyle = '#0f0'; ctx.fillText(`${fps} fps`, W - 86, 3); }
    frames++;
    if (t - fpsT > 250) { fps = Math.round(frames * 1000 / (t - fpsT)); frames = 0; fpsT = t;
      onStats({ fps, frameMs: 0.4, spiMs: 9.8, heapUsed: 1200, heapLimit: board?.free_heap_bytes || 60000, drawListBytes: 300 }); }
  }

  const start = (s) => {
    const hot = !!scene;
    scene = s;
    if (!hot || !ball) ball = { x: W / 2, y: H / 2, vx: s.ball.vx, vy: s.ball.vy, r: s.ball.r };
    else ball.r = s.ball.r;
    if (!raf) raf = requestAnimationFrame(frame);
    onLog(hot ? `[e32] hot-swapped build #${s.buildId} (fake runtime)` : `[e32] started build #${s.buildId} (fake runtime, ${storageKey})`);
    onLog(`hello on ${board?.name} (${W}x${H}), free heap ${board?.free_heap_bytes}`);
  };

  return {
    async load(src) {
      const buf = typeof src === 'string' ? await (await fetch(src)).arrayBuffer() : src;
      const bytes = new Uint8Array(buf);
      if (bytes[0] === 0 && bytes[1] === 0x61) { const e = new Error('fake runtime cannot run real wasm'); onError(e); throw e; }
      start(JSON.parse(new TextDecoder().decode(bytes)));
    },
    pause() { paused = true; }, resume() { paused = false; last = 0; },
    restart() { if (scene) { ball = null; const s = scene; scene = null; start(s); } },
    setRealisticSpeed(on) { realistic = !!on; }, setScale(s) { scale = s; applyScale(); }, setOverlay(on) { overlay = !!on; },
    screenshot() { return ctx.getImageData(0, 0, W, H); },
    pressButtons(mask, ms) { injected = mask; injectUntil = performance.now() + ms; },
    destroy() { cancelAnimationFrame(raf); ro.disconnect(); canvas.remove(); },
  };
}
