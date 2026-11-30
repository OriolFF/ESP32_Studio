// esp32_dev server: see server/API.md (the contract). Binds 127.0.0.1 only.
//
// Environment (all optional; mostly for tests):
//   E32_PORT                    port (default 5178; 0 = random)
//   E32_ROOT                    repo root (default: parent of server/)
//   E32_EXAMPLES_DIR            examples root (default <root>/examples)
//   E32_PROJECTS_DIR            user projects root (default <root>/projects; created if missing)
//   E32_BOARDS_DIR              board profiles (default <root>/boards)
//   E32_CACHE_DIR               build cache + settings (default <root>/.e32-cache)
//   E32_WASM_BUILD_SCRIPT       default <root>/hal/wasm/build_app.mjs
//   E32_ESP32_BUILD_SCRIPT      default <root>/hal/esp32/build_app.mjs
//   E32_LINUX_BUILD_SCRIPT      default <root>/hal/linux/build_app.mjs (boards with "target": "linux")
//   E32_LINUX_HOSTS             comma-separated user@host of Linux boards (UNO Q) to offer as ssh: devices
//   E32_SSH, E32_SSH_OPTS       ssh binary / extra options for ssh: devices (hal/linux/remote.mjs)
//   E32_ADB                     adb binary for adb: devices (default: PATH, then the Android SDK)
//   E32_ADB_DISCOVERY           0 = don't look for Linux boards on adb (tests)
//   E32_RESTORE_CONSOLE_SCRIPT  default <root>/hal/esp32/restore_console.sh
//   E32_SDCARD_SCRIPT           default <root>/../retro/tools/sdcard.py
//   E32_SERIAL_HELPER           default <root>/server/serial_helper.py
//   E32_ESPTOOL                 esptool for Devices > Identify (default: newest from arduino-cli, else esptool.py)
//   E32_SERIAL_GLOB             comma-separated port globs replacing the defaults (/dev/cu.usbserial-* ...)
//   E32_CHAT_MODULE             default <root>/server/chat/index.mjs
//   E32_CLAUDE_BIN              claude binary for the chat module (default "claude")
import http from 'node:http';
import fs from 'node:fs';
import fsp from 'node:fs/promises';
import path from 'node:path';
import { fileURLToPath, pathToFileURL } from 'node:url';
import { WebSocketServer } from 'ws';
import {
  ApiError, sendJson, sendError, readBody, readJson, onPath,
  badRequest, notFound, conflict, busy, toolMissing,
} from './util.mjs';
import { Projects, Watcher, isSource, etagOf, fileInfo } from './projects.mjs';
import { Boards } from './boards.mjs';
import { Builder } from './builds.mjs';
import { Hardware } from './hardware.mjs';
import { serveFrom, mimeOf, PLACEHOLDER_HTML } from './static.mjs';

const HERE = path.dirname(fileURLToPath(import.meta.url));
const API_VERSION = 1;
const SETTINGS_DEFAULTS = { autoBuild: true, debounceMs: 150, board: 'fnk0114s' };

export async function createServer(opts = {}) {
  const env = opts.env || process.env;
  const root = path.resolve(opts.root || env.E32_ROOT || path.join(HERE, '..'));
  const cfg = {
    root,
    port: opts.port ?? (env.E32_PORT !== undefined && env.E32_PORT !== '' ? Number(env.E32_PORT) : 5178),
    examplesDir: path.resolve(opts.examplesDir || env.E32_EXAMPLES_DIR || path.join(root, 'examples')),
    projectsDir: path.resolve(opts.projectsDir || env.E32_PROJECTS_DIR || path.join(root, 'projects')),
    boardsDir: path.resolve(opts.boardsDir || env.E32_BOARDS_DIR || path.join(root, 'boards')),
    cacheDir: path.resolve(opts.cacheDir || env.E32_CACHE_DIR || path.join(root, '.e32-cache')),
    wasmScript: path.resolve(env.E32_WASM_BUILD_SCRIPT || path.join(root, 'hal/wasm/build_app.mjs')),
    esp32Script: path.resolve(env.E32_ESP32_BUILD_SCRIPT || path.join(root, 'hal/esp32/build_app.mjs')),
    linuxScript: path.resolve(env.E32_LINUX_BUILD_SCRIPT || path.join(root, 'hal/linux/build_app.mjs')),
    restoreConsole: path.resolve(env.E32_RESTORE_CONSOLE_SCRIPT || path.join(root, 'hal/esp32/restore_console.sh')),
    sdcard: path.resolve(env.E32_SDCARD_SCRIPT || path.join(root, '..', 'retro', 'tools', 'sdcard.py')),
    serialHelper: path.resolve(env.E32_SERIAL_HELPER || path.join(HERE, 'serial_helper.py')),
    esptool: env.E32_ESPTOOL || null, // null = find the one arduino-cli installed (server/devices.mjs)
    portGlobs: env.E32_SERIAL_GLOB ? env.E32_SERIAL_GLOB.split(',').map((s) => s.trim()).filter(Boolean) : null,
    chatModule: path.resolve(env.E32_CHAT_MODULE || path.join(root, 'server/chat/index.mjs')),
    claudeBin: env.E32_CLAUDE_BIN || 'claude',
  };
  if (!Number.isInteger(cfg.port) || cfg.port < 0 || cfg.port > 65535) throw new Error(`bad E32_PORT: ${env.E32_PORT}`);
  fs.mkdirSync(cfg.cacheDir, { recursive: true });

  // ---------------- events ----------------
  const clients = new Set();
  const emit = (ev) => {
    const msg = JSON.stringify({ ...ev, ts: Date.now() });
    for (const ws of clients) if (ws.readyState === 1) ws.send(msg);
  };

  // ---------------- settings ----------------
  const boards = new Boards(cfg.boardsDir);
  const settingsFile = path.join(cfg.cacheDir, 'settings.json');
  let settings = { ...SETTINGS_DEFAULTS };
  if (!boards.exists(settings.board)) settings.board = boards.ids()[0] || settings.board;
  try { settings = sanitizeSettings({ ...settings, ...JSON.parse(fs.readFileSync(settingsFile, 'utf8')) }, settings, boards, true); } catch {}
  const saveSettings = () => fsp.writeFile(settingsFile, JSON.stringify(settings, null, 2)).catch(() => {});

  const projects = new Projects({ examplesDir: cfg.examplesDir, projectsDir: cfg.projectsDir, defaultBoard: () => settings.board });
  const builder = new Builder({
    root, cacheDir: cfg.cacheDir, projects, boards, emit, env,
    scripts: { wasm: cfg.wasmScript, esp32: cfg.esp32Script, linux: cfg.linuxScript },
  });
  const hardware = new Hardware({
    root, boards, projects, builder, emit, env, portGlobs: cfg.portGlobs,
    scripts: { restoreConsole: cfg.restoreConsole, sdcard: cfg.sdcard, serialHelper: cfg.serialHelper, esptool: cfg.esptool },
  });

  // ---------------- chat (optional module) ----------------
  let chat = null;
  let chatError = null;
  try {
    if (!fs.existsSync(cfg.chatModule)) throw new Error(`chat module not found: ${cfg.chatModule}`);
    const mod = await import(pathToFileURL(cfg.chatModule).href);
    chat = mod.createChat({ root, projectDir: (name) => projects.dir(name), emit, claudeBin: cfg.claudeBin, env });
  } catch (e) {
    chatError = e.message;
    if (!opts.quiet) console.warn(`[e32] chat disabled: ${e.message}`);
  }
  const needChat = () => { if (!chat) throw toolMissing(`chat unavailable: ${chatError}`); return chat; };

  // ---------------- auto-build ----------------
  const autoTimers = new Map();
  const scheduleAuto = (project) => {
    if (!settings.autoBuild) return;
    clearTimeout(autoTimers.get(project));
    autoTimers.set(project, setTimeout(() => {
      autoTimers.delete(project);
      if (!settings.autoBuild || !projects.find(project)) return;
      builder.build('wasm', { project, reason: 'auto' }).catch((e) => {
        if (!opts.quiet) console.warn(`[e32] auto-build ${project}: ${e.message}`);
      });
    }, settings.debounceMs));
  };
  const fileChanged = (ev) => {
    emit({ type: 'file.changed', ...ev });
    if (isSource(ev.path)) scheduleAuto(ev.project);
  };
  const watcher = new Watcher(projects, fileChanged);

  // ---------------- HTTP ----------------
  let boundPort = cfg.port;
  const allowedHost = (h) => {
    if (!h) return false;
    return h === `127.0.0.1:${boundPort}` || h === `localhost:${boundPort}` ||
      (boundPort === 80 && (h === '127.0.0.1' || h === 'localhost'));
  };
  const allowedOrigin = (o) => !o || o === `http://127.0.0.1:${boundPort}` || o === `http://localhost:${boundPort}`;

  const server = http.createServer(async (req, res) => {
    try {
      // DNS-rebinding / CSRF guard: this server can write files and flash boards.
      if (!allowedHost(req.headers.host)) throw new ApiError(403, 'BAD_REQUEST', 'bad Host header');
      if (req.method !== 'GET' && req.method !== 'HEAD' && !allowedOrigin(req.headers.origin)) {
        throw new ApiError(403, 'BAD_REQUEST', 'cross-origin request refused');
      }
      const rawPath = req.url.split('?')[0];
      const query = new URLSearchParams(req.url.includes('?') ? req.url.slice(req.url.indexOf('?') + 1) : '');
      let segs;
      try { segs = rawPath.split('/').slice(1).map(decodeURIComponent); } catch { throw badRequest('bad URL encoding'); }
      if (segs[0] === 'api') return await api(req, res, segs.slice(1), query);
      return serveStatic(req, res, segs);
    } catch (e) {
      sendError(res, e);
    }
  });

  function serveStatic(req, res, segs) {
    if (req.method !== 'GET' && req.method !== 'HEAD') throw new ApiError(405, 'BAD_REQUEST', 'method not allowed');
    const rest = (n) => segs.slice(n).join('/');
    let ok = false;
    if (segs[0] === 'runtime') ok = serveFrom(req, res, path.join(root, 'runtime'), rest(1));
    else if (segs[0] === 'hal') ok = rest(0) === 'hal/include/e32.h' && serveFrom(req, res, path.join(root, 'hal/include'), 'e32.h');
    else if (segs[0] === 'vendor' && segs[1] === 'monaco') ok = serveFrom(req, res, path.join(root, 'node_modules/monaco-editor/min'), rest(2), { cache: 'max-age=3600' });
    else if (segs[0] === 'boards') ok = serveFrom(req, res, cfg.boardsDir, rest(1));
    else if (segs[0] === 'artifacts') ok = segs.length >= 4 && serveFrom(req, res, path.join(cfg.cacheDir, 'artifacts'), rest(1), { cache: 'no-store' });
    else {
      const rel = rest(0);
      ok = serveFrom(req, res, path.join(root, 'web'), rel === '' ? 'index.html' : rel);
      if (!ok && rel === '') {
        res.writeHead(200, { 'Content-Type': 'text/html; charset=utf-8' });
        res.end(PLACEHOLDER_HTML);
        ok = true;
      }
    }
    if (!ok) throw notFound('not found');
  }

  async function api(req, res, s, query) {
    const m = req.method;
    const route = (method, ...pattern) => m === method && s.length === pattern.length && pattern.every((p, i) => p === '*' || p === s[i]);
    const json = (status, obj, headers) => sendJson(res, status, obj, headers);

    if (route('GET', 'health')) {
      return json(200, {
        ok: true, version: API_VERSION,
        tools: {
          emcc: onPath('em++', env.PATH) || onPath('emcc', env.PATH),
          arduinoCli: onPath('arduino-cli', env.PATH),
          claude: path.isAbsolute(cfg.claudeBin) ? fs.existsSync(cfg.claudeBin) : onPath(cfg.claudeBin, env.PATH),
          python3: onPath('python3', env.PATH),
          wasmBuildScript: fs.existsSync(cfg.wasmScript),
          esp32BuildScript: fs.existsSync(cfg.esp32Script),
          restoreConsoleScript: fs.existsSync(cfg.restoreConsole),
          sdcard: fs.existsSync(cfg.sdcard),
          chat: !!chat,
        },
      });
    }

    // ---- settings ----
    if (route('GET', 'settings')) return json(200, settings);
    if (route('PUT', 'settings')) {
      const body = await readJson(req);
      settings = sanitizeSettings({ ...settings, ...body }, settings, boards, false);
      await saveSettings();
      return json(200, settings);
    }

    // ---- boards ----
    if (route('GET', 'boards')) return json(200, boards.list());
    if (route('GET', 'boards', '*')) return json(200, boards.get(s[1]));

    // ---- projects ----
    if (route('GET', 'projects')) return json(200, projects.list());
    if (route('POST', 'projects')) {
      const body = await readJson(req);
      const from = body.from ?? 'hello';
      if (typeof from !== 'string') throw badRequest('from must be a project name');
      if (body.board !== undefined && !boards.exists(body.board)) throw notFound(`no such board: ${body.board}`);
      const p = await projects.create(body.name, from);
      const meta = projects.readMeta(p.dir);
      const board = body.board || meta.board || settings.board;
      await fsp.writeFile(path.join(p.dir, 'e32.json'), JSON.stringify({ ...meta, name: p.name, board }, null, 2) + '\n');
      if (chat) {
        try { await chat.writeProjectClaudeMd(p.name); } catch (e) { if (!opts.quiet) console.warn(`[e32] CLAUDE.md for ${p.name}: ${e.message}`); }
      }
      return json(201, { name: p.name, root: 'projects' });
    }
    if (route('GET', 'projects', '*')) {
      const p = projects.get(s[1]);
      return json(200, { name: p.name, root: p.root, board: projects.boardOf(p.name), files: await projects.listFiles(p.name) });
    }
    if (route('GET', 'projects', '*', 'files')) return json(200, await projects.listFiles(s[1]));
    if (s[0] === 'projects' && s.length >= 4 && s[2] === 'files') return fileRoute(req, res, s[1], s.slice(3).join('/'));
    if (route('POST', 'projects', '*', 'rename')) {
      const body = await readJson(req);
      return json(200, await renamePath(s[1], body.from, body.to));
    }

    // ---- builds ----
    if (route('POST', 'build', 'wasm') || route('POST', 'build', 'esp32')) {
      const body = await readJson(req);
      if (typeof body.project !== 'string') throw badRequest('project is required');
      if (body.board !== undefined && typeof body.board !== 'string') throw badRequest('board must be a string');
      const r = await builder.build(s[1], { project: body.project, board: body.board, reason: 'api' });
      if (r.code === 'TOOL_MISSING') throw toolMissing(r.error);
      return json(200, r);
    }

    // ---- board connection ----
    if (route('GET', 'ports')) return json(200, hardware.listPorts());
    if (route('GET', 'devices')) return json(200, hardware.listDevices());
    if (route('POST', 'devices', 'identify')) return json(200, await hardware.identify(await readJson(req)));
    if (route('POST', 'flash')) {
      const body = await readJson(req);
      if (typeof body.project !== 'string') throw badRequest('project is required');
      return json(200, await hardware.flash(body));
    }
    if (route('POST', 'flash', 'console')) return json(200, await hardware.flashConsole(await readJson(req)));
    if (route('GET', 'serial')) return json(200, hardware.serialStatus());
    if (route('POST', 'serial', 'open')) return json(200, hardware.openSerial(await readJson(req)));
    if (route('POST', 'serial', 'close')) return json(200, await hardware.closeSerial(await readJson(req)));
    if (route('POST', 'serial', 'write')) return json(200, hardware.writeSerial(await readJson(req)));
    if (route('POST', 'sd', 'put')) {
      const body = await readJson(req);
      if (typeof body.project !== 'string') throw badRequest('project is required');
      projects.get(body.project);
      return json(200, await hardware.sd('put', body));
    }
    if (route('GET', 'sd', 'ls')) return json(200, await hardware.sd('ls', { port: query.get('port') || undefined }));

    // ---- chat ----
    if (route('POST', 'chat')) {
      const body = await readJson(req);
      const c = needChat();
      if (typeof body.project !== 'string') throw badRequest('project is required');
      if (typeof body.message !== 'string' || !body.message.trim()) throw badRequest('message is required');
      if (body.sessionId !== undefined && body.sessionId !== null && typeof body.sessionId !== 'string') throw badRequest('sessionId must be a string');
      projects.get(body.project);
      let runId;
      try {
        runId = await c.start({ project: body.project, message: body.message, sessionId: body.sessionId || undefined });
      } catch (e) { throw chatErr(e); }
      return json(202, { runId });
    }
    if (route('POST', 'chat', 'stop')) {
      const body = await readJson(req);
      const c = needChat();
      if (typeof body.runId !== 'string') throw badRequest('runId is required');
      let ok;
      try { ok = await c.stop(body.runId); } catch (e) { throw chatErr(e); }
      if (!ok) throw notFound(`no such run: ${body.runId}`);
      return json(200, { ok: true });
    }
    if (route('GET', 'chat', 'sessions')) {
      const c = needChat();
      const project = query.get('project');
      projects.get(project);
      try { return json(200, await c.sessions(project)); } catch (e) { throw chatErr(e); }
    }

    throw notFound(`no route: ${m} /api/${s.join('/')}`);
  }

  async function fileRoute(req, res, project, rel) {
    const { abs, rel: clean } = projects.resolve(project, rel);
    const m = req.method;
    if (m === 'GET' || m === 'HEAD') {
      let st;
      try { st = await fsp.stat(abs); } catch { throw notFound(`no such file: ${clean}`); }
      if (!st.isFile()) throw badRequest(`not a file: ${clean}`);
      const etag = etagOf(st);
      res.writeHead(200, { 'Content-Type': mimeOf(abs), 'Content-Length': st.size, ETag: etag, 'Cache-Control': 'no-store' });
      if (m === 'HEAD') return res.end();
      fs.createReadStream(abs).on('error', () => res.destroy()).pipe(res);
      return;
    }
    if (m === 'PUT') {
      const body = await readBody(req);
      let st = null;
      try { st = await fsp.stat(abs); } catch {}
      if (st && !st.isFile()) throw badRequest(`not a file: ${clean}`);
      const ifMatch = req.headers['if-match'];
      if (ifMatch !== undefined) {
        const want = ifMatch.split(',').map((t) => t.trim().replace(/^W\//, ''));
        const cur = st ? etagOf(st) : null;
        if (!(want.includes('*') ? !!cur : cur && want.includes(cur))) {
          return sendJson(res, 409, { error: `file changed since it was read: ${clean}`, code: 'CONFLICT', etag: cur }, cur ? { ETag: cur } : {});
        }
      }
      await fsp.mkdir(path.dirname(abs), { recursive: true });
      projects.resolve(project, rel); // re-check after mkdir (a dir created concurrently could be a symlink)
      const tmp = path.join(path.dirname(abs), `.e32-tmp-${process.pid}-${Math.random().toString(36).slice(2)}`);
      await fsp.writeFile(tmp, body);
      try { await fsp.rename(tmp, abs); } catch (e) { await fsp.rm(tmp, { force: true }); throw e; }
      const nst = await fsp.stat(abs);
      watcher.expectWrite(abs, nst);
      fileChanged({ project, path: clean, source: 'api', mtime: Math.floor(nst.mtimeMs) });
      return sendJson(res, 200, fileInfo(clean, nst), { ETag: etagOf(nst) });
    }
    if (m === 'DELETE') {
      let st;
      try { st = await fsp.lstat(abs); } catch { throw notFound(`no such file: ${clean}`); }
      const removed = st.isDirectory() ? (await projects.listFiles(project)).filter((f) => f.path.startsWith(clean + '/')).map((f) => f.path) : [clean];
      const projRoot = abs.slice(0, abs.length - clean.length - 1);
      for (const r of removed) watcher.expectDelete(path.join(projRoot, ...r.split('/')));
      await fsp.rm(abs, { recursive: true, force: true });
      for (const r of removed) fileChanged({ project, path: r, source: 'api', deleted: true });
      return sendJson(res, 200, { ok: true });
    }
    throw new ApiError(405, 'BAD_REQUEST', 'method not allowed');
  }

  async function renamePath(project, from, to) {
    if (typeof from !== 'string' || typeof to !== 'string') throw badRequest('from and to are required');
    const a = projects.resolve(project, from);
    const b = projects.resolve(project, to);
    let st;
    try { st = await fsp.lstat(a.abs); } catch { throw notFound(`no such file: ${a.rel}`); }
    if (fs.existsSync(b.abs)) throw conflict(`already exists: ${b.rel}`);
    if (b.rel.startsWith(a.rel + '/')) throw badRequest('cannot move a folder into itself');
    const projRoot = a.abs.slice(0, a.abs.length - a.rel.length - 1);
    const moved = st.isDirectory()
      ? (await projects.listFiles(project)).filter((f) => f.path.startsWith(a.rel + '/')).map((f) => f.path.slice(a.rel.length + 1))
      : [''];
    await fsp.mkdir(path.dirname(b.abs), { recursive: true });
    await fsp.rename(a.abs, b.abs);
    for (const sub of moved) {
      const fromRel = sub ? `${a.rel}/${sub}` : a.rel;
      const toRel = sub ? `${b.rel}/${sub}` : b.rel;
      const toAbs = path.join(projRoot, ...toRel.split('/'));
      watcher.expectDelete(path.join(projRoot, ...fromRel.split('/')));
      let nst = null;
      try { nst = await fsp.stat(toAbs); watcher.expectWrite(toAbs, nst); } catch {}
      fileChanged({ project, path: fromRel, source: 'api', deleted: true });
      fileChanged({ project, path: toRel, source: 'api', ...(nst ? { mtime: Math.floor(nst.mtimeMs) } : {}) });
    }
    return { ok: true };
  }

  // ---------------- WebSocket ----------------
  const wss = new WebSocketServer({ noServer: true, maxPayload: 1 << 20 });
  server.on('upgrade', (req, socket, head) => {
    const p = req.url.split('?')[0];
    if (p !== '/events' || !allowedHost(req.headers.host) || !allowedOrigin(req.headers.origin)) {
      socket.write('HTTP/1.1 403 Forbidden\r\nConnection: close\r\n\r\n');
      socket.destroy();
      return;
    }
    wss.handleUpgrade(req, socket, head, (ws) => {
      clients.add(ws);
      ws.on('close', () => clients.delete(ws));
      ws.on('error', () => clients.delete(ws));
      ws.on('message', (data) => {
        let msg;
        try { msg = JSON.parse(data.toString()); } catch { return; }
        if (msg && msg.type === 'ping') ws.send(JSON.stringify({ type: 'pong', ts: Date.now() }));
      });
      ws.send(JSON.stringify({ type: 'hello', version: API_VERSION, settings, ts: Date.now() }));
    });
  });

  await new Promise((resolve, reject) => {
    server.once('error', reject);
    server.listen(cfg.port, '127.0.0.1', () => { server.off('error', reject); resolve(); });
  });
  boundPort = server.address().port;
  const url = `http://127.0.0.1:${boundPort}`;

  let closed = false;
  async function close() {
    if (closed) return;
    closed = true;
    watcher.close();
    for (const t of autoTimers.values()) clearTimeout(t);
    try { chat?.close(); } catch {}
    builder.close();
    hardware.close();
    for (const ws of clients) try { ws.terminate(); } catch {}
    wss.close();
    server.closeAllConnections?.();
    await new Promise((r) => server.close(() => r()));
  }

  return { server, url, port: boundPort, close, config: cfg, emit, builder, hardware, projects };
}

/** Map an error thrown by the chat module ({code, message}) to an ApiError. */
function chatErr(e) {
  if (e instanceof ApiError) return e;
  const map = { BUSY: 409, CONFLICT: 409, NOT_FOUND: 404, BAD_REQUEST: 400, TOOL_MISSING: 503 };
  const status = map[e?.code];
  return status ? new ApiError(status, e.code, e.message) : new ApiError(500, 'FAILED', String(e?.message || e));
}

function sanitizeSettings(next, prev, boards, lenient) {
  const out = { ...prev };
  const fail = (msg) => { if (!lenient) throw badRequest(msg); };
  if (next.autoBuild !== undefined) {
    if (typeof next.autoBuild === 'boolean') out.autoBuild = next.autoBuild; else fail('autoBuild must be a boolean');
  }
  if (next.debounceMs !== undefined) {
    if (Number.isInteger(next.debounceMs) && next.debounceMs >= 0 && next.debounceMs <= 60_000) out.debounceMs = next.debounceMs;
    else fail('debounceMs must be an integer 0..60000');
  }
  if (next.board !== undefined) {
    if (typeof next.board === 'string' && boards.exists(next.board)) out.board = next.board;
    else if (!lenient) throw notFound(`no such board: ${next.board}`);
  }
  return out;
}

// ---------------- main ----------------
const isMain = (() => {
  try { return fs.realpathSync(process.argv[1]) === fs.realpathSync(fileURLToPath(import.meta.url)); } catch { return false; }
})();

if (isMain) {
  const app = await createServer().catch((e) => {
    console.error(`[e32] cannot start: ${e.message}`);
    process.exit(1);
  });
  console.log(`esp32_dev listening on ${app.url}`);
  const stop = async () => { await app.close(); process.exit(0); };
  process.on('SIGINT', stop);
  process.on('SIGTERM', stop);
}
