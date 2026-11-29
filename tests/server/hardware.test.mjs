// Ports, serial monitor, flash, restore console, SD card: fake tools and fake ports only.
// E32_SERIAL_GLOB points at a temp dir, so the real /dev/cu.usbserial-* is never touched.
import { test, before, after, describe } from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import { startServer } from './helpers.mjs';

describe('no port connected', () => {
  let s;
  before(async () => { s = await startServer(); });
  after(async () => { await s?.stop(); });

  test('GET /api/ports is empty', async () => {
    const r = await s.api('GET', '/api/ports');
    assert.equal(r.status, 200);
    assert.deepEqual(r.body, []);
  });

  test('flash, console, serial and sd fail with NO_PORT', async () => {
    const calls = [
      ['POST', '/api/flash', { project: 'hello' }],
      ['POST', '/api/flash/console', {}],
      ['POST', '/api/serial/open', {}],
      ['POST', '/api/sd/put', { project: 'hello', files: ['main.cpp'] }],
      ['GET', '/api/sd/ls'],
    ];
    for (const [m, p, b] of calls) {
      const r = await s.api(m, p, b);
      assert.equal(r.status, 400, `${m} ${p}: ${JSON.stringify(r.body)}`);
      assert.equal(r.body.code, 'NO_PORT', `${m} ${p}`);
    }
  });

  test('an explicit port that is not detected is refused', async () => {
    const r = await s.api('POST', '/api/serial/open', { port: '/dev/cu.usbserial-130' });
    assert.equal(r.body.code, 'NO_PORT');
    const f = await s.api('POST', '/api/flash', { project: 'hello', port: '/etc/passwd' });
    assert.equal(f.body.code, 'NO_PORT');
  });

  test('write without an open monitor is a bad request', async () => {
    const r = await s.api('POST', '/api/serial/write', { data: 'x' });
    assert.equal(r.status, 400);
  });
});

describe('fake port', () => {
  let s, ev, port;
  before(async () => {
    s = await startServer({ fakePorts: ['tty.fake-1'] });
    port = path.join(s.devDir, 'tty.fake-1');
    ev = await s.events();
  });
  after(async () => { await s?.stop(); });

  test('GET /api/ports lists it (not likely: no profile glob matches)', async () => {
    const r = await s.api('GET', '/api/ports');
    assert.deepEqual(r.body, [{ path: port, likely: false }]);
  });

  test('serial monitor: open, data, write, close', async () => {
    let r = await s.api('POST', '/api/serial/open', {});
    assert.deepEqual(r.body, { ok: true, port });
    const boot = await ev.waitFor((e) => e.type === 'serial.data' && e.text.includes('boot'));
    assert.equal(boot.port, port);
    assert.match(boot.text, /115200/);
    r = await s.api('POST', '/api/serial/write', { port, data: 'hi\n' });
    assert.deepEqual(r.body, { ok: true });
    await ev.waitFor((e) => e.type === 'serial.data' && e.text.includes('echo:hi'));
    r = await s.api('POST', '/api/serial/close', { port });
    assert.deepEqual(r.body, { ok: true });
    const closed = await ev.waitFor((e) => e.type === 'serial.closed');
    assert.equal(closed.reason, 'closed');
  });

  test('flash closes the monitor, streams flash.*, reopens the monitor', async () => {
    await s.api('POST', '/api/serial/open', { port, baud: 115200 });
    await ev.waitFor((e) => e.type === 'serial.data' && e.text.includes('boot'));
    ev.clear();
    const r = await s.api('POST', '/api/flash', { project: 'hello' });
    assert.equal(r.status, 200, JSON.stringify(r.body));
    assert.equal(r.body.ok, true);
    assert.equal(r.body.port, port);
    assert.equal(typeof r.body.durationMs, 'number');
    const types = ev.events.map((e) => e.type);
    const iClosed = types.indexOf('serial.closed');
    const iStart = types.indexOf('flash.start');
    assert.ok(iClosed >= 0 && iClosed < iStart, types.join(','));
    assert.equal(ev.events[iClosed].reason, 'flash');
    const start = ev.events[iStart];
    assert.equal(start.project, 'hello');
    const logs = ev.events.filter((e) => e.type === 'flash.log' && e.flashId === start.flashId).map((e) => e.line);
    assert.ok(logs.includes(`Uploading to ${port}`), logs.join('\n'));
    const done = ev.events.find((e) => e.type === 'flash.done');
    assert.equal(done.ok, true);
    assert.equal(done.flashId, start.flashId);
    await ev.waitFor((e) => e.type === 'serial.data' && e.text.includes('boot'), 3000); // reopened
    await s.api('POST', '/api/serial/close', {});
  });

  test('flash failure reports ok:false with the error', async () => {
    const f = await startServer({ fakePorts: ['tty.fake-2'], env: { FAKE_FLASH_FAIL: '1' } });
    try {
      const r = await f.api('POST', '/api/flash', { project: 'hello' });
      assert.equal(r.body.ok, false);
      assert.match(r.body.error, /Failed to connect/);
    } finally { await f.stop(); }
  });

  test('restore console runs the script with PORT set', async () => {
    ev.clear();
    const r = await s.api('POST', '/api/flash/console', {});
    assert.equal(r.body.ok, true, JSON.stringify(r.body));
    const log = ev.events.find((e) => e.type === 'flash.log');
    assert.equal(log.line, `restoring console on PORT=${port} args=--port ${port}`);
  });

  test('sd put: project files only; sd ls', async () => {
    let r = await s.api('POST', '/api/sd/put', { project: 'hello', files: ['main.cpp'] });
    assert.equal(r.body.ok, true);
    assert.equal(r.body.output, `sdcard --port ${port} put ${fs.realpathSync(path.join(s.examples, 'hello/main.cpp'))}`);
    r = await s.api('POST', '/api/sd/put', { project: 'hello', files: ['../../../etc/passwd'] });
    assert.equal(r.body.code, 'PATH_OUTSIDE_PROJECT');
    r = await s.api('POST', '/api/sd/put', { project: 'hello', files: ['nope.bin'] });
    assert.equal(r.body.code, 'BAD_REQUEST');
    r = await s.api('POST', '/api/sd/put', { project: 'hello', files: [] });
    assert.equal(r.body.code, 'BAD_REQUEST');
    r = await s.api('GET', `/api/sd/ls?port=${encodeURIComponent(port)}`);
    assert.deepEqual(r.body, { ok: true, output: `sdcard --port ${port} ls` });
  });

  test('missing esp32 script -> TOOL_MISSING', async () => {
    const f = await startServer({ fakePorts: ['tty.fake-3'], env: { E32_ESP32_BUILD_SCRIPT: '/nonexistent.mjs', E32_RESTORE_CONSOLE_SCRIPT: '/nonexistent.sh' } });
    try {
      assert.equal((await f.api('POST', '/api/flash', { project: 'hello' })).body.code, 'TOOL_MISSING');
      assert.equal((await f.api('POST', '/api/flash/console', {})).body.code, 'TOOL_MISSING');
      assert.equal((await f.api('POST', '/api/build/esp32', { project: 'hello' })).body.code, 'TOOL_MISSING');
    } finally { await f.stop(); }
  });

  test('ports: profile glob match marks a port likely', async () => {
    // A board dir whose profile glob points at the fake dev dir.
    const boardsDir = path.join(s.tmp, 'boards');
    fs.mkdirSync(boardsDir, { recursive: true });
    const prof = JSON.parse(fs.readFileSync(new URL('../../boards/fnk0114s.json', import.meta.url), 'utf8'));
    prof.usb_port_glob = path.join(s.devDir, 'tty.fake-*');
    fs.writeFileSync(path.join(boardsDir, 'fnk0114s.json'), JSON.stringify(prof));
    const f = await startServer({ fakePorts: ['tty.fake-9'], env: { E32_BOARDS_DIR: boardsDir, E32_SERIAL_GLOB: path.join(s.devDir, 'tty.fake-*') } });
    try {
      const r = await f.api('GET', '/api/ports');
      assert.ok(r.body.length >= 1);
      assert.ok(r.body.every((p) => p.likely === true));
    } finally { await f.stop(); }
  });
});
