// Test helpers: start `node server/index.mjs` on a random port against temp copies of the
// project roots with fake build/flash/serial/sd tools, plus a WebSocket event collector.
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import { spawn } from 'node:child_process';
import { fileURLToPath } from 'node:url';
import WebSocket from 'ws';

const HERE = path.dirname(fileURLToPath(import.meta.url));
export const REPO = path.resolve(HERE, '../..');
export const FIX = path.join(HERE, 'fixtures');

/**
 * Start a server. opts.env overrides/extends the test env. Returns
 * {url, tmp, examples, projects, cache, devDir, api, raw, events(), stop()}.
 */
export async function startServer(opts = {}) {
  const tmp = fs.realpathSync(fs.mkdtempSync(path.join(os.tmpdir(), 'e32-server-test-')));
  const examples = path.join(tmp, 'examples');
  const projects = path.join(tmp, 'projects');
  const cache = path.join(tmp, 'cache');
  const devDir = path.join(tmp, 'dev');
  fs.mkdirSync(examples, { recursive: true });
  fs.mkdirSync(devDir, { recursive: true });
  fs.cpSync(path.join(REPO, 'examples/hello'), path.join(examples, 'hello'), { recursive: true });
  for (const p of opts.fakePorts || []) fs.writeFileSync(path.join(devDir, p), '');
  const env = {
    ...process.env,
    E32_PORT: '0',
    E32_ROOT: REPO,
    E32_EXAMPLES_DIR: examples,
    E32_PROJECTS_DIR: projects,
    E32_CACHE_DIR: cache,
    E32_WASM_BUILD_SCRIPT: path.join(FIX, 'fake_wasm_build.mjs'),
    E32_ESP32_BUILD_SCRIPT: path.join(FIX, 'fake_esp32_build.mjs'),
    E32_RESTORE_CONSOLE_SCRIPT: path.join(FIX, 'fake_restore_console.sh'),
    E32_SDCARD_SCRIPT: path.join(FIX, 'fake_sdcard.mjs'),
    E32_SERIAL_HELPER: path.join(FIX, 'fake_serial_helper.mjs'),
    E32_ESPTOOL: path.join(FIX, 'fake_esptool.mjs'),
    E32_SERIAL_GLOB: path.join(devDir, 'tty.fake-*'), // never the real /dev/cu.usbserial-*
    E32_LINUX_HOSTS: '',        // no ssh: devices unless a test adds them
    E32_ADB_DISCOVERY: '0',     // never probe real adb devices (phones) from tests
    E32_CHAT_MODULE: path.join(tmp, 'no-chat-module.mjs'),
    ...opts.env,
  };
  const child = spawn(process.execPath, [path.join(REPO, 'server/index.mjs')], { env, stdio: ['ignore', 'pipe', 'pipe'] });
  let stderr = '';
  child.stderr.on('data', (d) => { stderr += d; });
  const url = await new Promise((resolve, reject) => {
    let out = '';
    const t = setTimeout(() => reject(new Error(`server did not start: ${stderr}`)), 10_000);
    child.stdout.on('data', (d) => {
      out += d;
      const m = /listening on (http:\/\/127\.0\.0\.1:\d+)/.exec(out);
      if (m) { clearTimeout(t); resolve(m[1]); }
    });
    child.on('exit', (code) => { clearTimeout(t); reject(new Error(`server exited ${code}: ${stderr}`)); });
  });
  const sockets = [];

  async function raw(method, p, { body, headers = {} } = {}) {
    const init = { method, headers: { ...headers } };
    if (body !== undefined) {
      if (typeof body === 'string' || Buffer.isBuffer(body)) init.body = body;
      else { init.body = JSON.stringify(body); init.headers['Content-Type'] = 'application/json'; }
    }
    return fetch(url + p, init);
  }
  async function api(method, p, body, headers) {
    const r = await raw(method, p, { body, headers });
    const text = await r.text();
    let json;
    try { json = JSON.parse(text); } catch { json = text; }
    return { status: r.status, body: json, headers: r.headers };
  }

  /** Open /events; returns {events, waitFor(pred, ms), close()}. */
  async function events() {
    const ws = new WebSocket(url.replace('http', 'ws') + '/events');
    sockets.push(ws);
    const list = [];
    const waiters = [];
    ws.on('message', (d) => {
      const ev = JSON.parse(d.toString());
      list.push(ev);
      for (const w of [...waiters]) if (w.pred(ev)) { waiters.splice(waiters.indexOf(w), 1); clearTimeout(w.t); w.resolve(ev); }
    });
    await new Promise((res, rej) => { ws.once('open', res); ws.once('error', rej); });
    return {
      events: list,
      ws,
      waitFor(pred, ms = 5000) {
        const hit = list.find(pred);
        if (hit) return Promise.resolve(hit);
        return new Promise((resolve, reject) => {
          const w = { pred, resolve };
          w.t = setTimeout(() => { waiters.splice(waiters.indexOf(w), 1); reject(new Error(`timed out waiting for event; got: ${list.map((e) => e.type).join(',')}`)); }, ms);
          waiters.push(w);
        });
      },
      clear() { list.length = 0; },
      close() { ws.close(); },
    };
  }

  async function stop() {
    for (const s of sockets) try { s.terminate(); } catch {}
    if (child.exitCode === null) {
      child.kill('SIGTERM');
      await new Promise((r) => { const t = setTimeout(() => { child.kill('SIGKILL'); r(); }, 3000); child.once('exit', () => { clearTimeout(t); r(); }); });
    }
    fs.rmSync(tmp, { recursive: true, force: true });
  }

  return { url, tmp, examples, projects, cache, devDir, api, raw, events, stop, child, stderr: () => stderr };
}

export const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
