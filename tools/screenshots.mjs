#!/usr/bin/env node
// Regenerates the README screenshots in docs/img/ from the real IDE.
//
//   node tools/screenshots.mjs [--no-chat] [--skip-ide] [--headed]   (npm run docs:screenshots)
//
// Runs the server and headless Chrome on a throwaway copy of examples/ (.e32-cache/shots).
// Without --no-chat it sends one real message to Claude for the IDE shot (costs a few cents).
import { spawn } from 'node:child_process';
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';
import WebSocket from 'ws';

const root = path.join(path.dirname(fileURLToPath(import.meta.url)), '..');
const args = new Set(process.argv.slice(2));
const out = path.join(root, 'docs', 'img');
const work = path.join(root, '.e32-cache', 'shots');
fs.rmSync(work, { recursive: true, force: true });
fs.mkdirSync(path.join(work, 'projects'), { recursive: true });
fs.mkdirSync(out, { recursive: true });
// Skip .e32/ (chat session ids): resuming the user's own chat in the copy would mix the two.
fs.cpSync(path.join(root, 'examples'), path.join(work, 'examples'), { recursive: true, filter: (s) => !s.split(path.sep).includes('.e32') });
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));

const port = 5800 + Math.floor(Math.random() * 300);
const server = spawn(process.execPath, [path.join(root, 'server', 'index.mjs')], {
  env: { ...process.env, E32_PORT: String(port), E32_EXAMPLES_DIR: path.join(work, 'examples'),
    E32_PROJECTS_DIR: path.join(work, 'projects'), E32_CACHE_DIR: path.join(work, 'cache') },
  stdio: ['ignore', 'pipe', 'pipe'],
});
let serverLog = '';
server.stdout.on('data', (d) => { serverLog += d; });
server.stderr.on('data', (d) => { serverLog += d; });
for (let i = 0; i < 100 && !serverLog.includes('listening'); i++) await sleep(100);

const cdpPort = 9800 + Math.floor(Math.random() * 150);
const chrome = spawn('/Applications/Google Chrome.app/Contents/MacOS/Google Chrome', [
  ...(args.has('--headed') ? [] : ['--headless=new']), `--remote-debugging-port=${cdpPort}`,
  `--user-data-dir=${path.join(work, 'chrome-profile')}`, '--window-size=1600,1000',
  '--no-first-run', '--no-default-browser-check', 'about:blank'], { stdio: 'ignore' });
let targets;
for (let i = 0; i < 100 && !targets; i++) { try { targets = await (await fetch(`http://127.0.0.1:${cdpPort}/json`)).json(); } catch { await sleep(200); } }
const ws = new WebSocket(targets.find((t) => t.type === 'page').webSocketDebuggerUrl);
await new Promise((r) => ws.on('open', r));
let id = 0; const pending = new Map();
ws.on('message', (d) => { const m = JSON.parse(d); if (m.id && pending.has(m.id)) { pending.get(m.id)(m); pending.delete(m.id); } });
const send = (method, params = {}) => new Promise((r) => { const i = ++id; pending.set(i, r); ws.send(JSON.stringify({ id: i, method, params })); });
const ev = async (expr) => {
  const r = await send('Runtime.evaluate', { expression: expr, awaitPromise: true, returnByValue: true });
  if (r.result?.exceptionDetails) throw new Error(r.result.exceptionDetails.exception?.description || r.result.exceptionDetails.text);
  return r.result?.result?.value;
};
const waitFor = async (expr, ms = 30000) => { const t = Date.now(); while (Date.now() - t < ms) { try { if (await ev(expr)) return true; } catch {} await sleep(100); } return false; };
const save = (name, b64) => { fs.writeFileSync(path.join(out, name), Buffer.from(b64, 'base64')); console.log('wrote docs/img/' + name); };
const shotPage = async (name) => save(name, (await send('Page.captureScreenshot', { format: 'png' })).result.data);
// The emulator screen at 1x, exactly the app's pixels.
const shotScreen = async (name) => {
  await ev(`e32Ide.emu.setScale(1)`); await sleep(150);
  const r = await ev(`(()=>{const b=document.querySelector('#emu-container canvas').getBoundingClientRect(); return {x:b.x,y:b.y,width:b.width,height:b.height}})()`);
  save(name, (await send('Page.captureScreenshot', { format: 'png', clip: { ...r, scale: 1 } })).result.data);
  await ev(`e32Ide.emu.setScale('auto')`);
};
const loaded = () => ev('e32Ide.state.loadedBuildId');
const waitNewBuild = async (prev) => { if (!(await waitFor(`e32Ide.state.loadedBuildId && e32Ide.state.loadedBuildId !== ${JSON.stringify(prev)}`, 60000))) throw new Error('no build\n' + serverLog.slice(-2000)); await sleep(400); };
const openProject = async (name) => { const p = await loaded(); await ev(`e32Ide.openProject(${JSON.stringify(name)})`); await waitNewBuild(p); };
const buttons = (mask, ms) => ev(`e32Ide.emu.instance.pressButtons(${mask}, ${ms})`);
// Touch = mouse on the canvas, in screen pixels of the app.
const toPage = async (x, y) => ev(`(()=>{const c=document.querySelector('#emu-container canvas'), b=c.getBoundingClientRect(), s=e32Ide.emu.instance.screenshot(); return [b.x + (${x}+0.5)*b.width/s.width, b.y + (${y}+0.5)*b.height/s.height]})()`);
const mouse = async (type, x, y) => { const [px, py] = await toPage(x, y); await send('Input.dispatchMouseEvent', { type, x: px, y: py, button: 'left', buttons: type === 'mouseReleased' ? 0 : 1, clickCount: 1 }); };
const stroke = async (pts) => { await mouse('mousePressed', ...pts[0]); for (const p of pts.slice(1)) { await mouse('mouseMoved', ...p); await sleep(16); } await mouse('mouseReleased', ...pts.at(-1)); await sleep(100); };
const BTN = { UP: 1, DOWN: 2, LEFT: 4, RIGHT: 8, A: 16, R: 512, START: 1024 };

try {
  await send('Runtime.enable'); await send('Page.enable');
  await send('Emulation.setDeviceMetricsOverride', { width: 1600, height: 1000, deviceScaleFactor: 1, mobile: false });
  await send('Page.navigate', { url: `http://127.0.0.1:${port}/` });
  if (!(await waitFor('window.e32Ide?.state.loadedBuildId', 60000))) throw new Error('IDE did not load\n' + serverLog.slice(-2000));
  await sleep(800);

  // Every board profile running hello (emulator only).
  const boards = await ev('e32Ide.state.boards.map(b => b.id)');
  for (const b of boards) {
    const p = await loaded();
    await ev(`e32Ide.selectBoard(${JSON.stringify(b)})`);
    await waitNewBuild(p);
    await shotScreen(`board-${b}.png`);
  }
  await ev(`e32Ide.selectBoard('fnk0114s')`); await sleep(1500);

  // Examples.
  await openProject('arcade');
  await buttons(BTN.START, 150); await sleep(1500);
  for (let i = 0; i < 6; i++) { await buttons(i % 2 ? BTN.DOWN | BTN.RIGHT : BTN.UP | BTN.RIGHT, 350); await sleep(350); }
  await buttons(BTN.A, 100); await sleep(120);
  await shotScreen('arcade.png');

  await openProject('touch_paint');
  await mouse('mousePressed', 0, 0); await mouse('mouseReleased', 0, 0); // focus
  for (let k = 0; k < 4; k++) {
    const pts = []; for (let i = 0; i <= 40; i++) pts.push([40 + i * 10, Math.round(120 + k * 40 + 25 * Math.sin(i / 4 + k))]);
    await stroke(pts);
    await buttons(BTN.R, 120); await sleep(250);
  }
  await shotScreen('touch_paint.png');

  await openProject('ui_demo');
  await buttons(BTN.DOWN, 100); await sleep(250);
  await shotScreen('ui_demo.png');

  await openProject('starfall');
  await buttons(BTN.A, 120); await sleep(300);
  for (let i = 0; i < 9; i++) { await buttons(i % 4 < 2 ? BTN.LEFT : BTN.RIGHT, 500); await sleep(500); }
  await shotScreen('starfall.png');

  // The whole IDE on hello, with a Claude exchange in the chat panel.
  if (args.has('--skip-ide')) throw Object.assign(new Error('skip'), { skip: true });
  await openProject('hello');
  if (!args.has('--no-chat')) {
    await ev(`window.__chatDone=0; e32Ide.bus.on('*', e => { if (e.type==='chat.done') window.__chatDone++; })`);
    await ev(`(()=>{const t=document.querySelector('.e32-chat-input'); t.value='Count the wall bounces and show the count in the top right corner'; t.dispatchEvent(new Event('input',{bubbles:true})); t.dispatchEvent(new KeyboardEvent('keydown',{key:'Enter',bubbles:true}));})()`);
    if (!(await waitFor('window.__chatDone >= 1', 300000))) throw new Error('chat did not finish');
    await sleep(3000);
  }
  await shotPage('ide.png');
} catch (e) {
  if (!e.skip) { console.error(e.stack || e); process.exitCode = 1; }
} finally {
  ws.close(); chrome.kill(); server.kill();
}
