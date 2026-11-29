// The real server/serial_helper.py against a pseudo-terminal (never the board's port).
import { test, before, after } from 'node:test';
import assert from 'node:assert/strict';
import path from 'node:path';
import { spawn } from 'node:child_process';
import { startServer, FIX } from './helpers.mjs';

let s, ev, pty, ptyPath;
before(async () => {
  pty = spawn('python3', [path.join(FIX, 'pty_echo.py')], { stdio: ['pipe', 'pipe', 'inherit'] });
  ptyPath = await new Promise((res) => pty.stdout.once('data', (d) => res(d.toString().trim())));
  s = await startServer({ env: { E32_SERIAL_HELPER: path.resolve(FIX, '../../../server/serial_helper.py'), E32_SERIAL_GLOB: ptyPath } });
  ev = await s.events();
});
after(async () => { await s?.stop(); pty?.stdin.end(); pty?.kill(); });

test('serial_helper.py relays both directions', async () => {
  const ports = await s.api('GET', '/api/ports');
  assert.deepEqual(ports.body, [{ path: ptyPath, likely: false }]);
  const r = await s.api('POST', '/api/serial/open', { baud: 115200 });
  assert.deepEqual(r.body, { ok: true, port: ptyPath });
  await new Promise((res) => setTimeout(res, 200));
  await s.api('POST', '/api/serial/write', { data: 'ping\n' });
  const d = await ev.waitFor((e) => e.type === 'serial.data' && ev.events.filter((x) => x.type === 'serial.data').map((x) => x.text).join('').includes('pty:ping'), 5000);
  assert.equal(d.port, ptyPath);
  await s.api('POST', '/api/serial/close', {});
  const c = await ev.waitFor((e) => e.type === 'serial.closed');
  assert.equal(c.reason, 'closed');
});
