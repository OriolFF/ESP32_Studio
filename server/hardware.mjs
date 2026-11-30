// Board connection: serial port detection, serial monitor (via serial_helper.py), flashing,
// restoring the console firmware, and the SD card tool.
//
// Linux boards (Arduino UNO Q) are devices too, listed next to the serial ports with names
// ssh:user@host and adb:<serial> (hal/linux/remote.mjs). For them Upload builds and starts the
// app on the board, the monitor follows the app's log, and Identify asks the board over the same
// connection. Restore console and the SD tool are ESP32 only.
import fs from 'node:fs';
import path from 'node:path';
import { spawn } from 'node:child_process';
import { globSimple, globToRegExp, lineSplitter, noPort, busy, badRequest, toolMissing, stripAnsi } from './util.mjs';
import { buildError } from './builds.mjs';
import { readUsbInfo, findEsptool, parseEsptool, parseBootLog } from './devices.mjs';
import { isLinuxDevice, parseDevice, followArgs, exec as remoteExec, listAdbLinux, listSshHosts } from '../hal/linux/remote.mjs';
import { REMOTE } from '../hal/linux/build_app.mjs';

/** Spawn a helper by extension: .mjs/.js with node, .py with python3, .sh with bash, else directly. */
export function spawnTool(file, args, opts) {
  const ext = path.extname(file);
  if (ext === '.mjs' || ext === '.js') return spawn(process.execPath, [file, ...args], opts);
  if (ext === '.py') return spawn('python3', [file, ...args], opts);
  if (ext === '.sh') return spawn('bash', [file, ...args], opts);
  return spawn(file, args, opts);
}

/** Run a tool to completion, streaming lines. Resolves {code, signal, output, tail}. */
function runTool(file, args, { env, cwd, onLine, timeoutMs, registry }) {
  return new Promise((resolve) => {
    const child = spawnTool(file, args, { env, cwd, stdio: ['ignore', 'pipe', 'pipe'] });
    registry?.add(child);
    const lines = [];
    let open = 2, exit = null;
    const timer = timeoutMs ? setTimeout(() => { lines.push(`[e32] timed out after ${timeoutMs} ms`); child.kill('SIGKILL'); }, timeoutMs) : null;
    const handle = (stream) => (line) => { lines.push(stripAnsi(line)); onLine?.(stream, line); };
    const done = () => {
      if (open > 0 || !exit) return;
      clearTimeout(timer);
      registry?.delete(child);
      resolve({ ...exit, output: lines.join('\n'), tail: lines.slice(-40), json: null });
    };
    lineSplitter(child.stdout, handle('stdout'));
    lineSplitter(child.stderr, handle('stderr'));
    child.stdout.on('close', () => { open--; done(); });
    child.stderr.on('close', () => { open--; done(); });
    child.on('error', (e) => { lines.push(e.message); exit = { code: -1, signal: null }; open = 0; done(); });
    child.on('exit', (code, signal) => { exit = { code, signal }; done(); });
  });
}

export class Hardware {
  constructor({ root, boards, projects, builder, emit, env, scripts, portGlobs }) {
    this.root = root;
    this.boards = boards;
    this.projects = projects;
    this.builder = builder;
    this.emit = emit;
    this.env = env;
    this.scripts = scripts; // {restoreConsole, sdcard, serialHelper}
    this.portGlobsOverride = portGlobs; // array or null
    this.serials = new Map(); // port -> {child, baud, decoder, closing}
    this.flashing = new Set(); // ports
    this.children = new Set();
    this.nextFlashId = 1;
    this.identified = new Map(); // port -> last identify() result (dropped when the port goes away)
    this.usbInfo = readUsbInfo;  // replaceable in tests
    this.linuxDevices = () => this._linuxDevices(); // replaceable in tests
  }

  /** ssh:/adb: devices for Linux board profiles (none when there is no such profile). */
  _linuxDevices() {
    const profiles = [];
    for (const id of this.boards.ids()) { try { const b = this.boards.get(id); if (b.target === 'linux') profiles.push(b); } catch {} }
    const env = this.env || process.env;
    const out = listSshHosts(profiles, env);
    if (profiles.length && env.E32_ADB_DISCOVERY !== '0') { try { out.push(...listAdbLinux(env)); } catch {} }
    return out;
  }

  candidateGlobs() {
    if (this.portGlobsOverride) return this.portGlobsOverride;
    return ['/dev/cu.usbserial-*', '/dev/cu.wchusbserial*', '/dev/cu.SLAB_USBtoUART*', '/dev/cu.usbmodem*', ...this.boards.portGlobs()];
  }

  listPorts() {
    const likelyRes = this.boards.portGlobs().map((g) => ({ dir: path.dirname(g), re: globToRegExp(path.basename(g)) }));
    const seen = new Set();
    const out = [];
    for (const g of this.candidateGlobs()) {
      for (const p of globSimple(g)) {
        if (seen.has(p)) continue;
        seen.add(p);
        out.push({ path: p, likely: likelyRes.some((l) => path.dirname(p) === l.dir && l.re.test(path.basename(p))) });
      }
    }
    out.sort((a, b) => (b.likely - a.likely) || a.path.localeCompare(b.path));
    // Linux boards go first when there are any: they are only listed when configured or found.
    let linux = [];
    try { linux = this.linuxDevices().filter((d) => !seen.has(d)).map((d) => ({ path: d, likely: true, linux: true })); } catch {}
    return [...linux, ...out];
  }

  /** listPorts() plus the USB adapter behind each port and the last identify() result. */
  listDevices() {
    const ports = this.listPorts();
    for (const p of this.identified.keys()) if (!ports.some((x) => x.path === p)) this.identified.delete(p);
    let usb = new Map();
    try { usb = this.usbInfo(ports.map((p) => p.path)); } catch {}
    const linuxUsb = (p) => {
      const d = parseDevice(p);
      return d.kind === 'ssh' ? { adapter: 'Linux board over SSH (network)' } : { adapter: 'Linux board over adb (USB)', serial: d.serial };
    };
    return ports.map((p) => ({
      ...p, usb: (p.linux ? linuxUsb(p.path) : usb.get(p.path)) || null, info: this.identified.get(p.path) || null,
      busy: this.flashing.has(p.path), monitor: this.serials.has(p.path),
    }));
  }

  /**
   * Ask the chip on a port what it is (esptool flash_id), then reset it and read its boot log
   * for a few seconds to see what firmware runs. Resets the board; the app restarts.
   */
  async identify({ port, listenMs = 3500 } = {}) {
    listenMs = Number(listenMs);
    if (!Number.isFinite(listenMs) || listenMs < 100 || listenMs > 15_000) throw badRequest('listenMs must be 100..15000');
    port = this.resolvePort(port);
    if (this.flashing.has(port)) throw busy(`busy: ${port}`);
    if (isLinuxDevice(port)) return this._identifyLinux(port);
    const monitor = this.serials.get(port);
    const reopenBaud = monitor ? monitor.baud : null;
    if (monitor) await this._killSerial(port, 'identify');
    this.flashing.add(port);
    const t0 = Date.now();
    try {
      const esptool = this.scripts.esptool || findEsptool(this.env);
      const r = await runTool(esptool, ['--port', port, '--after', 'hard_reset', 'flash_id'], {
        env: this.env, cwd: this.root, timeoutMs: 30_000, registry: this.children,
      });
      const chip = parseEsptool(r.output);
      if (r.code !== 0 || !chip.chip) {
        const why = r.tail.filter((l) => /error|could not|not found|failed|busy/i.test(l)).pop() || r.tail.at(-1) || `esptool exited ${r.code}`;
        return { ok: false, port, error: why, durationMs: Date.now() - t0 };
      }
      const boot = await this._listen(port, 115200, listenMs);
      const res = { ok: true, port, ...chip, running: parseBootLog(boot), at: new Date().toISOString(), durationMs: Date.now() - t0 };
      this.identified.set(port, strip(res));
      return res;
    } finally {
      this.flashing.delete(port);
      if (reopenBaud) try { this.openSerial({ port, baud: reopenBaud }); } catch {}
    }
  }

  /** Identify a Linux board: what it is, whether it can build apps, which e32 app runs. Doesn't restart anything. */
  async _identifyLinux(port) {
    const t0 = Date.now();
    const r = await remoteExec(port, REMOTE.identify, { env: this.env, timeoutMs: 20_000, registry: this.children });
    const kv = {};
    const missing = [];
    for (const line of r.output.split('\n')) {
      const m = /^(\w+)=(.*)$/.exec(line.trim());
      if (!m) continue;
      if (m[1] === 'missing') missing.push(m[2]); else kv[m[1]] = m[2];
    }
    if (r.code !== 0 || !kv.kernel) {
      const why = r.output.trim().split('\n').filter(Boolean).pop() || `exit ${r.code}`;
      return { ok: false, port, error: why, durationMs: Date.now() - t0 };
    }
    const boot = kv.boot ? parseBootLog(kv.boot) : null;
    const running = kv.app
      ? (boot && boot.kind === 'e32' ? boot : { kind: 'e32', app: kv.app, boardName: kv.model || 'Linux board', boardId: null })
      : { kind: 'unknown', lines: ['no esp32_dev app running'] };
    const res = {
      ok: true, port, chip: kv.model || 'Linux board', os: kv.os || null, kernel: kv.kernel, user: kv.user || null,
      memory: kv.mem ? Number(kv.mem) * 1024 : null, missing, running,
      ...(missing.length ? { error: `can't build apps yet, missing ${missing.join(', ')}: on the board run sudo apt install build-essential libsdl2-dev` } : {}),
      at: new Date().toISOString(), durationMs: Date.now() - t0,
    };
    this.identified.set(port, strip(res));
    return res;
  }

  /** Read a port for ms milliseconds with the serial helper; resolves the text (never rejects). */
  _listen(port, baud, ms) {
    return new Promise((resolve) => {
      let text = '';
      let child;
      try { child = spawnTool(this.scripts.serialHelper, [port, String(baud)], { env: this.env, stdio: ['pipe', 'pipe', 'ignore'] }); } catch { resolve(''); return; }
      this.children.add(child);
      child.stdout.setEncoding('utf8');
      child.stdout.on('data', (d) => { text += d; });
      child.stdin.on('error', () => {});
      const t = setTimeout(() => { try { child.stdin.end(); child.kill('SIGTERM'); } catch {} }, ms);
      child.on('error', () => {});
      child.on('close', () => { clearTimeout(t); this.children.delete(child); resolve(text); });
    });
  }

  /** Validate a requested port (must be a detected one) or pick the default. */
  resolvePort(port) {
    const ports = this.listPorts();
    if (port !== undefined && port !== null && port !== '') {
      if (typeof port !== 'string') throw badRequest('port must be a string');
      if (!ports.some((p) => p.path === port)) throw noPort(`port not found: ${port}`);
      return port;
    }
    if (ports.length === 0) throw noPort();
    return ports[0].path;
  }

  // ---------------- serial monitor ----------------

  openSerial({ port, baud = 115200 } = {}) {
    port = this.resolvePort(port);
    baud = Number(baud);
    if (!Number.isInteger(baud) || baud < 300 || baud > 4_000_000) throw badRequest('bad baud rate');
    if (this.flashing.has(port)) throw busy(`flashing ${port}`);
    const cur = this.serials.get(port);
    if (cur && !cur.closing) {
      if (cur.baud === baud) return { ok: true, port };
      this._killSerial(port, 'reopen');
    }
    let child;
    if (isLinuxDevice(port)) {
      // A Linux board's "serial" output is the running app's log (baud is ignored).
      const [cmd, args] = followArgs(port, REMOTE.log, this.env);
      child = spawn(cmd, args, { env: this.env, stdio: ['pipe', 'pipe', 'pipe'] });
      // If something else still holds the pipes after ssh/adb exits, don't wait for them to close.
      child.on('exit', () => setTimeout(() => { child.stdout.destroy(); child.stderr.destroy(); }, 500));
    } else {
      child = spawnTool(this.scripts.serialHelper, [port, String(baud)], { env: this.env, stdio: ['pipe', 'pipe', 'pipe'] });
    }
    const s = { child, baud, decoder: new TextDecoder('utf-8'), closing: false, reason: null, stderr: '' };
    this.serials.set(port, s);
    child.stdout.on('data', (buf) => {
      const text = s.decoder.decode(buf, { stream: true });
      if (text) this.emit({ type: 'serial.data', port, text });
    });
    child.stderr.setEncoding('utf8');
    child.stderr.on('data', (d) => { s.stderr = (s.stderr + d).slice(-2000); });
    child.stdin.on('error', () => {});
    s.exited = new Promise((res) => child.on('close', (code) => {
      if (this.serials.get(port) === s) this.serials.delete(port);
      const reason = s.reason || (s.stderr.trim() ? s.stderr.trim().split('\n').pop() : `helper exited (${code})`);
      this.emit({ type: 'serial.closed', port, reason });
      res();
    }));
    child.on('error', (e) => { s.stderr += e.message; });
    return { ok: true, port };
  }

  _killSerial(port, reason) {
    const s = this.serials.get(port);
    if (!s) return Promise.resolve();
    s.closing = true;
    s.reason = reason;
    this.serials.delete(port);
    try { s.child.stdin.end(); } catch {}
    try { s.child.kill('SIGTERM'); } catch {}
    const t = setTimeout(() => { try { s.child.kill('SIGKILL'); } catch {} }, 1500);
    return s.exited.finally(() => clearTimeout(t));
  }

  async closeSerial({ port } = {}) {
    if (port) {
      if (typeof port !== 'string') throw badRequest('port must be a string');
      await this._killSerial(port, 'closed');
    } else {
      await Promise.all([...this.serials.keys()].map((p) => this._killSerial(p, 'closed')));
    }
    return { ok: true };
  }

  writeSerial({ port, data }) {
    if (typeof data !== 'string') throw badRequest('data must be a string');
    let s;
    if (port) s = this.serials.get(port);
    else s = [...this.serials.values()][0];
    if (!s) throw badRequest('serial monitor is not open on that port');
    s.child.stdin.write(data);
    return { ok: true };
  }

  serialStatus() { return [...this.serials.entries()].map(([port, s]) => ({ port, baud: s.baud })); }

  // ---------------- flashing ----------------

  /** Common wrapper: lock the port, close the monitor, run, reopen the monitor, emit flash.* events. */
  async _withPort(port, project, fn) {
    if (this.flashing.has(port)) throw busy(`already flashing ${port}`);
    this.flashing.add(port);
    const flashId = String(this.nextFlashId++);
    const t0 = Date.now();
    const monitor = this.serials.get(port);
    const reopenBaud = monitor ? monitor.baud : null;
    let res;
    try {
      if (monitor) await this._killSerial(port, 'flash');
      this.emit({ type: 'flash.start', flashId, ...(project ? { project } : {}), port });
      const log = (stream, line) => this.emit({ type: 'flash.log', flashId, port, stream, line });
      try {
        res = await fn(log);
      } catch (e) {
        res = { ok: false, error: e.message };
      }
      res = { ok: !!res.ok, flashId, port, durationMs: Date.now() - t0, ...(project ? { project } : {}), ...strip(res) };
      this.emit({ type: 'flash.done', ...res });
    } finally {
      this.flashing.delete(port);
      if (reopenBaud) {
        // The board resets after an upload; give it a moment, then reopen the monitor.
        setTimeout(() => {
          try { this.openSerial({ port, baud: reopenBaud }); } catch (e) { this.emit({ type: 'serial.closed', port, reason: `reopen failed: ${e.message}` }); }
        }, 300);
      }
    }
    return res;
  }

  async flash({ project, board, port }) {
    const p = this.projects.get(project);
    board = board || this.projects.boardOf(p.name);
    const profile = this.boards.get(board);
    const linux = profile.target === 'linux';
    const script = this.builder.boardScript(board);
    if (!fs.existsSync(script)) throw toolMissing(`${linux ? 'Linux' : 'ESP32'} build script not found: ${script}`);
    port = this.resolvePort(port);
    if (linux !== isLinuxDevice(port)) {
      throw badRequest(linux
        ? `${profile.name} is a Linux board: pick its ssh: or adb: device, not ${port}`
        : `${port} is a Linux board; the IDE board is ${profile.name}. Switch the board to a Linux one (e.g. uno-q) to upload there`);
    }
    return this._withPort(port, p.name, (log) => this.builder.lockEsp32(p.name, async () => {
      const r = await this.builder.runEsp32Script({ project: p.name, board, upload: true, port, onLine: log });
      const ok = r.code === 0 && (r.json ? r.json.ok !== false : true);
      const out = { ok, diagnostics: r.diagnostics };
      if (r.json?.size) out.size = r.json.size;
      if (!ok) out.error = buildError(r);
      return out;
    }));
  }

  async flashConsole({ port }) {
    const script = this.scripts.restoreConsole;
    if (!fs.existsSync(script)) throw toolMissing(`restore console script not found: ${script}`);
    port = this.resolvePort(port);
    if (isLinuxDevice(port)) throw badRequest('restore console is for the FNK0114S (ESP32), not Linux boards');
    return this._withPort(port, null, async (log) => {
      const r = await runTool(script, ['--port', port], {
        env: { ...this.env, PORT: port }, cwd: this.root, onLine: log, timeoutMs: 20 * 60_000, registry: this.children,
      });
      return r.code === 0 ? { ok: true } : { ok: false, error: buildError(r) };
    });
  }

  // ---------------- SD card ----------------

  async sd(cmd, { project, files, port }) {
    const script = this.scripts.sdcard;
    if (!fs.existsSync(script)) throw toolMissing(`sdcard tool not found: ${script}`);
    const args = [];
    if (cmd === 'put') {
      if (!Array.isArray(files) || files.length === 0 || !files.every((f) => typeof f === 'string')) throw badRequest('files must be a non-empty array of project paths');
      for (const f of files) {
        const { abs } = this.projects.resolve(project, f);
        let st;
        try { st = fs.statSync(abs); } catch { throw badRequest(`not a file: ${f}`); }
        if (!st.isFile()) throw badRequest(`not a file: ${f}`);
        args.push(abs);
      }
    }
    port = this.resolvePort(port);
    if (isLinuxDevice(port)) throw badRequest('the SD tool is for ESP32 boards; on a Linux board e32_file_* uses ~/.local/share/e32/<app>');
    if (this.flashing.has(port)) throw busy(`flashing ${port}`);
    // sdcard.py needs the port to itself.
    const monitor = this.serials.get(port);
    const reopenBaud = monitor ? monitor.baud : null;
    if (monitor) await this._killSerial(port, 'sdcard');
    this.flashing.add(port);
    try {
      const r = await runTool(script, ['--port', port, cmd, ...args], { env: this.env, cwd: this.root, timeoutMs: 30 * 60_000, registry: this.children });
      const output = r.output.split('\n').map((l) => l.replace(/^.*\r/, '')).join('\n');
      return { ok: r.code === 0, output };
    } finally {
      this.flashing.delete(port);
      if (reopenBaud) try { this.openSerial({ port, baud: reopenBaud }); } catch {}
    }
  }

  close() {
    for (const port of [...this.serials.keys()]) this._killSerial(port, 'server shutdown');
    for (const c of this.children) try { c.kill('SIGKILL'); } catch {}
  }
}

function strip(r) {
  const { ok, ...rest } = r;
  return rest;
}
