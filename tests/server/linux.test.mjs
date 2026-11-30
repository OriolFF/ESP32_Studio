// Linux boards (Arduino UNO Q) through the server API: an ssh: device from E32_LINUX_HOSTS,
// upload (the real hal/linux build script; a fake ssh runs the "board" side here under a temp
// HOME), the app log as the serial monitor, identify, and the ESP32-only routes refusing it.
// Needs SDL2 + a C compiler for the build on the "board" (skipped without sdl2-config).
import { test, before, after, describe } from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import { spawnSync } from 'node:child_process';
import { startServer, REPO } from './helpers.mjs';

const FAKE_SSH = path.join(REPO, 'tests', 'linux', 'fixtures', 'fake_ssh.mjs');
const DEV = 'ssh:arduino@uno-q-test';
const skip = spawnSync('sdl2-config', ['--version']).status === 0 ? false : 'SDL2 not installed (brew install sdl2)';

describe('Linux board over ssh', { skip }, () => {
  let s, ev, home;
  before(async () => {
    home = fs.mkdtempSync(path.join(os.tmpdir(), 'e32-board-home-')); // the "board"'s HOME
    s = await startServer({ env: { E32_LINUX_HOSTS: 'arduino@uno-q-test', E32_SSH: FAKE_SSH, E32_HEADLESS: '1', FAKE_HOME: home } });
    ev = await s.events();
  });
  after(async () => {
    try { process.kill(Number(fs.readFileSync(path.join(home, 'e32', 'app.pid'), 'utf8')), 'SIGKILL'); } catch {}
    await s?.stop();
  });

  test('the ssh device is listed first and described', async () => {
    const r = await s.api('GET', '/api/ports');
    assert.deepEqual(r.body[0], { path: DEV, likely: true, linux: true });
    const d = await s.api('GET', '/api/devices');
    assert.equal(d.body[0].usb.adapter, 'Linux board over SSH (network)');
  });

  test('ESP32 board + Linux device (and the reverse) is refused', async () => {
    let r = await s.api('POST', '/api/flash', { project: 'hello', board: 'fnk0114s', port: DEV });
    assert.equal(r.status, 400);
    assert.match(r.body.error.message || r.body.error, /is a Linux board/);
    r = await s.api('POST', '/api/flash/console', { port: DEV });
    assert.equal(r.status, 400);
  });

  test('upload builds on the board, starts the app; the monitor shows its log; identify sees it', { timeout: 120_000 }, async () => {
    let r = await s.api('POST', '/api/flash', { project: 'hello', board: 'uno-q', port: DEV });
    assert.equal(r.status, 200, JSON.stringify(r.body));
    assert.equal(r.body.ok, true, JSON.stringify(r.body));
    assert.equal(r.body.port, DEV);
    await ev.waitFor((e) => e.type === 'flash.log' && /e32: started hello/.test(e.line));

    r = await s.api('POST', '/api/serial/open', { port: DEV });
    assert.deepEqual(r.body, { ok: true, port: DEV });
    await ev.waitFor((e) => e.type === 'serial.data' && e.text.includes('hello on Arduino UNO Q'));
    await s.api('POST', '/api/serial/close', { port: DEV });

    r = await s.api('POST', '/api/devices/identify', { port: DEV });
    assert.equal(r.body.ok, true, JSON.stringify(r.body));
    assert.deepEqual(r.body.running, { kind: 'e32', boardName: 'Arduino UNO Q', boardId: 'uno-q', app: 'hello' });
    assert.ok(r.body.kernel);
  });

  test('POST /api/build/esp32 on a Linux board compiles with hal/linux', { timeout: 120_000 }, async () => {
    const r = await s.api('POST', '/api/build/esp32', { project: 'hello', board: 'uno-q' });
    assert.equal(r.body.ok, true, JSON.stringify(r.body));
    assert.ok(fs.existsSync(path.join(s.cache, 'linux', 'hello', 'uno-q', 'out', 'app')));
  });
});
