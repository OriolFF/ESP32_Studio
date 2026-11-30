#!/usr/bin/env node
// End-to-end: real server + real em++ build + real runtime + real Monaco IDE in Chrome, and
// (unless --no-chat) a real Claude chat round trip. Not part of `npm test` (slow, costs money).
//
//   node tests/e2e/ide.e2e.mjs [--no-chat] [--headed]
//
// Works on a throwaway copy of examples/ under .e32-cache/e2e (inside the repo so that
// `npm run build:wasm`, which Claude runs, finds the root package.json).
// Chrome is driven over the DevTools protocol (127.0.0.1 only, throwaway profile).
// CDP driver adapted from the Phase 4 agent's scratch script.
import { spawn } from 'node:child_process';
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';
import WebSocket from 'ws';

const root = path.join(path.dirname(fileURLToPath(import.meta.url)), '..', '..');
const args = new Set(process.argv.slice(2));
const work = path.join(root, '.e32-cache', 'e2e');
fs.rmSync(work, { recursive: true, force: true });
fs.mkdirSync(work, { recursive: true });
// Skip .e32/ (chat session ids): resuming the user's own chat in the copy would mix the two.
fs.cpSync(path.join(root, 'examples'), path.join(work, 'examples'), { recursive: true, filter: (s) => !s.split(path.sep).includes('.e32') });
fs.mkdirSync(path.join(work, 'projects'));
fs.mkdirSync(path.join(work, 'dev'));
for (const n of ['tty.fake-a', 'tty.fake-b']) fs.writeFileSync(path.join(work, 'dev', n), '');
const MAIN = path.join(work, 'examples', 'hello', 'main.cpp');

const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
const results = [];
const check = (name, ok, detail = '') => { results.push({ name, ok: !!ok }); console.log(`${ok ? 'PASS' : 'FAIL'} ${name}${detail ? '  ' + detail : ''}`); };

// ---- server
const port = 5300 + Math.floor(Math.random() * 500);
const server = spawn(process.execPath, [path.join(root, 'server', 'index.mjs')], {
  env: { ...process.env, E32_PORT: String(port), E32_EXAMPLES_DIR: path.join(work, 'examples'),
    E32_PROJECTS_DIR: path.join(work, 'projects'), E32_CACHE_DIR: path.join(work, 'cache'),
    // Two fake boards and fake tools: the test never touches a real USB port.
    E32_SERIAL_GLOB: path.join(work, 'dev', 'tty.fake-*'),
    E32_SERIAL_HELPER: path.join(root, 'tests/server/fixtures/fake_serial_helper.mjs'),
    E32_ESPTOOL: path.join(root, 'tests/server/fixtures/fake_esptool.mjs'),
    E32_FAKE_BOOT: '[e32] Freenove FNK0114S (fnk0114s), app "starfall", 480x320, E32 API 1' },
  stdio: ['ignore', 'pipe', 'pipe'],
});
let serverLog = '';
server.stdout.on('data', (d) => { serverLog += d; });
server.stderr.on('data', (d) => { serverLog += d; });
for (let i = 0; i < 100 && !serverLog.includes('listening'); i++) await sleep(100);

// ---- chrome
const cdpPort = 9400 + Math.floor(Math.random() * 400);
const chrome = spawn('/Applications/Google Chrome.app/Contents/MacOS/Google Chrome', [
  ...(args.has('--headed') ? [] : ['--headless=new']), `--remote-debugging-port=${cdpPort}`,
  `--user-data-dir=${path.join(work, 'chrome-profile')}`, '--window-size=1600,1000',
  '--no-first-run', '--no-default-browser-check', '--autoplay-policy=no-user-gesture-required', 'about:blank'], { stdio: 'ignore' });
let targets;
for (let i = 0; i < 100 && !targets; i++) { try { targets = await (await fetch(`http://127.0.0.1:${cdpPort}/json`)).json(); } catch { await sleep(200); } }
const ws = new WebSocket(targets.find((t) => t.type === 'page').webSocketDebuggerUrl);
await new Promise((r) => ws.on('open', r));
let id = 0; const pending = new Map(); const logs = [];
ws.on('message', (d) => {
  const m = JSON.parse(d);
  if (m.id && pending.has(m.id)) { pending.get(m.id)(m); pending.delete(m.id); }
  if (m.method === 'Runtime.exceptionThrown') logs.push('[exception] ' + (m.params.exceptionDetails.exception?.description || m.params.exceptionDetails.text));
  if (m.method === 'Runtime.consoleAPICalled' && m.params.type === 'error') logs.push('[console.error] ' + m.params.args.map((a) => a.value ?? a.description).join(' '));
  if (m.method === 'Page.javascriptDialogOpening') logs.push('[DIALOG] ' + m.params.message);
});
const send = (method, params = {}) => new Promise((r) => { const i = ++id; pending.set(i, r); ws.send(JSON.stringify({ id: i, method, params })); });
const ev = async (expr) => {
  const r = await send('Runtime.evaluate', { expression: expr, awaitPromise: true, returnByValue: true });
  if (r.result?.exceptionDetails) throw new Error(r.result.exceptionDetails.exception?.description || r.result.exceptionDetails.text);
  return r.result?.result?.value;
};
const waitFor = async (expr, ms = 10000) => { const t = Date.now(); while (Date.now() - t < ms) { try { if (await ev(expr)) return true; } catch {} await sleep(100); } return false; };
const key = async (k, code, keyCode, modifiers = 0) => {
  await send('Input.dispatchKeyEvent', { type: 'keyDown', key: k, code, windowsVirtualKeyCode: keyCode, modifiers, text: modifiers ? undefined : (k.length === 1 ? k : undefined) });
  await send('Input.dispatchKeyEvent', { type: 'keyUp', key: k, code, windowsVirtualKeyCode: keyCode, modifiers });
};
const shot = async (name) => { const r = await send('Page.captureScreenshot', { format: 'png' }); const p = path.join(work, name); fs.writeFileSync(p, Buffer.from(r.result.data, 'base64')); return p; };
// Pixel helpers on the emulator's logical screen.
const pixel = (x, y) => ev(`(()=>{const s=e32Ide.emu.instance.screenshot(); const i=(${y}*s.width+${x})*4; return [s.data[i],s.data[i+1],s.data[i+2]]})()`);
const countColor = (pred) => ev(`(()=>{const d=e32Ide.emu.instance.screenshot().data; let n=0; for(let i=0;i<d.length;i+=4){const r=d[i],g=d[i+1],b=d[i+2]; if(${pred}) n++;} return n})()`);

try {
  await send('Runtime.enable'); await send('Page.enable');
  await send('Emulation.setDeviceMetricsOverride', { width: 1600, height: 1000, deviceScaleFactor: 1, mobile: false });
  await send('Page.navigate', { url: `http://127.0.0.1:${port}/` });

  // 1. IDE opens hello and the emulator runs it.
  check('IDE loads hello and the emulator runs a build', await waitFor('window.e32Ide?.state.loadedBuildId', 30000));
  await ev(`window.__chat=[]; e32Ide.bus.on('*', e => { if (e.type && e.type.startsWith('chat.')) window.__chat.push(e); })`);
  await sleep(500);
  const bg = await pixel(2, 300);
  check('background is hello\'s RGB(16,24,48)', bg[0] === 16 && bg[1] === 24 && bg[2] === 49, JSON.stringify(bg));
  const red0 = await countColor('r>200&&g<60&&b<60');
  check('red ball visible', red0 > 300, `${red0} px`);
  await shot('e2e-1-open.png');

  // The whole emulator screen is visible (not cropped) at a large and a small window size.
  const screenFits = `(() => { const c = document.querySelector('#emu-container'), k = c.querySelector('canvas');
    const a = c.getBoundingClientRect(), b = k.getBoundingClientRect();
    return b.width > 50 && b.left >= a.left - 1 && b.right <= a.right + 1 && b.top >= a.top - 1 && b.bottom <= a.bottom + 1; })()`;
  check('emulator screen fits its panel (1600x1000)', await ev(screenFits));
  await send('Emulation.setDeviceMetricsOverride', { width: 1100, height: 620, deviceScaleFactor: 1, mobile: false });
  check('emulator screen fits its panel (1100x620)', await waitFor(screenFits, 3000));
  await send('Emulation.setDeviceMetricsOverride', { width: 1600, height: 1000, deviceScaleFactor: 1, mobile: false });
  await waitFor(screenFits, 3000);

  // 2. Edit in Monaco, Cmd+S, see the change, nothing else touched.
  const before = await ev('e32Ide.state.loadedBuildId');
  await ev(`(()=>{const ed=e32Ide.editor.editor; ed.focus(); const m=ed.getModel(); m.pushEditOperations([], [{range:m.getFullModelRange(), text:m.getValue().replace('E32_RGB(16, 24, 48)','E32_RGB(0, 96, 0)')}], ()=>null)})()`);
  const t0 = Date.now();
  await key('s', 'KeyS', 83, 4 /* meta */);
  const swapped = await waitFor(`e32Ide.state.loadedBuildId !== ${JSON.stringify(before)}`, 15000);
  const ms = Date.now() - t0;
  await sleep(150);
  const bg2 = await pixel(2, 300);
  check('save -> hot swap -> new background', swapped && bg2[1] > 90 && bg2[0] === 0, `${JSON.stringify(bg2)} in ${ms} ms`);
  check('save -> new frame under 2 s', swapped && ms < 2000, `${ms} ms; status bar: ${await ev("document.querySelector('#st-latency')?.textContent")}`);
  check('file saved on disk', fs.readFileSync(MAIN, 'utf8').includes('E32_RGB(0, 96, 0)'));
  await shot('e2e-2-edited.png');

  // 3. Compiler error -> Monaco marker, old build keeps running.
  await ev(`(()=>{const m=e32Ide.editor.editor.getModel(); m.pushEditOperations([], [{range:{startLineNumber:1,startColumn:1,endLineNumber:1,endColumn:1}, text:'int broken = undefined_name;\\n'}], ()=>null)})()`);
  await key('s', 'KeyS', 83, 4);
  check('compile error shows as an editor marker', await waitFor('monaco.editor.getModelMarkers({}).some(m => m.startLineNumber === 1)', 15000));
  await ev(`(()=>{const m=e32Ide.editor.editor.getModel(); m.pushEditOperations([], [{range:{startLineNumber:1,startColumn:1,endLineNumber:2,endColumn:1}, text:''}], ()=>null)})()`);
  await key('s', 'KeyS', 83, 4);
  check('fixing it clears the marker', await waitFor('monaco.editor.getModelMarkers({}).length === 0', 15000));
  await sleep(800);

  // 4. Chat round trip with the real claude.
  if (!args.has('--no-chat')) {
    const sendChat = async (text) => {
      await ev(`(()=>{const t=document.querySelector('.e32-chat-input'); t.focus(); t.value=${JSON.stringify(text)}; t.dispatchEvent(new Event('input',{bubbles:true})); t.dispatchEvent(new KeyboardEvent('keydown',{key:'Enter',bubbles:true}))})()`);
    };
    const nDone = () => ev(`window.__chat.filter(e=>e.type==='chat.done').length`);
    const b1 = await ev('e32Ide.state.loadedBuildId');
    await sendChat('make the ball yellow and twice as fast');
    const done1 = await waitFor('window.__chat.some(e=>e.type==="chat.done")', 240000);
    const d1 = await ev('window.__chat.find(e=>e.type==="chat.done")');
    check('chat run 1 finishes ok', done1 && d1?.ok, JSON.stringify({ ok: d1?.ok, files: d1?.filesChanged, cost: d1?.costUsd }));
    const src = fs.readFileSync(MAIN, 'utf8');
    check('Claude changed main.cpp (yellow, faster)', /E32_YELLOW|E32_RGB\(\s*2[0-9]{2}\s*,\s*2[0-9]{2}\s*,\s*[0-5]?[0-9]\s*\)/.test(src) && /240|2\s*\*|\* *2/.test(src), src.match(/.*vx.*\n/)?.[0]?.trim());
    check('editor buffer refreshed with Claude\'s edit', await waitFor(`e32Ide.editor.editor.getModel().getValue() === ${JSON.stringify(src)}`, 10000));
    check('emulator reloaded after Claude\'s edit', await waitFor(`e32Ide.state.loadedBuildId !== ${JSON.stringify(b1)}`, 20000));
    await sleep(500);
    const yellow = await countColor('r>200&&g>200&&b<60');
    check('yellow ball visible in the emulator', yellow > 300, `${yellow} px`);
    check('chat shows a diff summary', await ev(`/main\\.cpp/.test(document.querySelector('.e32-chat-input').closest('*:not(textarea)').parentElement.innerText)`));
    await shot('e2e-3-chat.png');
    await sendChat('In one word: what colour is the ball now?');
    const done2 = await waitFor('window.__chat.filter(e=>e.type==="chat.done").length >= 2', 180000);
    const dones = await ev('window.__chat.filter(e=>e.type==="chat.done")');
    const starts = await ev('window.__chat.filter(e=>e.type==="chat.start")');
    check('follow-up continues the same session', done2 && dones[1]?.sessionId && dones[1].sessionId === dones[0].sessionId,
      `${dones[0]?.sessionId} / ${dones[1]?.sessionId}; start2.sessionId=${starts[1]?.sessionId}`);
    const reply = await ev(`window.__chat.filter(e=>e.type==='chat.delta' && e.runId===${JSON.stringify(dones[1]?.runId)}).map(e=>e.text).join('')`);
    check('follow-up answer mentions yellow', /yellow/i.test(reply || ''), JSON.stringify((reply || '').slice(0, 80)));
    void nDone;
    await shot('e2e-4-followup.png');
  }
  // ---- devices: two boards plugged in, none picked yet -> Upload asks which one first
  await ev(`localStorage.removeItem('e32.port')`);
  await ev(`document.querySelector('#btn-devices').click()`);
  check('Devices dialog lists both boards', await waitFor(`document.querySelectorAll('.modal .device').length === 2`, 5000));
  await ev(`document.querySelector('.modal .device:nth-child(2) button').click()`);
  check('Identify shows chip and running app', await waitFor(`/ESP32-D0WD-V3/.test(document.querySelector('.modal .device:nth-child(2)').innerText) && /starfall/.test(document.querySelector('.modal .device:nth-child(2)').innerText)`, 15000));
  await shot('e2e-devices.png');
  await ev(`document.querySelector('.modal .device:nth-child(2) input').click()`);
  await ev(`[...document.querySelectorAll('.modal .actions button')].find(b=>b.textContent==='Use this device').click()`);
  check('picked device is used and remembered', await waitFor(`/tty\.fake-b/.test(document.querySelector('#device-label').textContent) && /fake-b/.test(localStorage.getItem('e32.port'))`, 5000),
    await ev(`document.querySelector('#device-label').textContent`));
  await ev(`localStorage.removeItem('e32.port')`);
  await ev(`document.querySelector('#btn-upload').click()`);
  check('Upload asks which device when several are connected', await waitFor(`document.querySelector('.modal h2')?.textContent === 'Connected devices'`, 5000));
  await ev(`[...document.querySelectorAll('.modal .actions button')].find(b=>b.textContent==='Cancel').click()`);
  check('cancelling the device choice cancels the upload', await waitFor(`!document.querySelector('.modal')`, 3000) && !(await ev(`document.querySelector('#btn-upload').disabled`)));
  check('no page exceptions or dialogs', logs.length === 0, logs.join(' | ').slice(0, 300));
} catch (e) {
  check('e2e script ran without throwing', false, e.stack);
} finally {
  ws.close(); chrome.kill(); server.kill();
}
const failed = results.filter((r) => !r.ok).length;
console.log(`\n${results.length - failed}/${results.length} passed; screenshots in ${work}`);
process.exit(failed ? 1 : 0);
