// esp32_dev Claude chat bridge (Phase 5). Contract: server/API.md, "Chat module".
//
// Each chat message runs Claude Code headless in the project folder:
//   claude -p --output-format stream-json --verbose --include-partial-messages
//          --permission-mode dontAsk --setting-sources project,local --strict-mcp-config
//          --tools Read,Edit,Write,Glob,Grep,Bash --append-system-prompt <SYSTEM_APPEND>
//          --allowedTools Read Glob Grep Edit(./**) Write(./**) "Bash(npm run build:wasm*)"
//          [--resume <sessionId>]
// with the message on stdin, and maps its stream-json output to chat.* events.
import { spawn } from 'node:child_process';
import fs from 'node:fs';
import path from 'node:path';
import { createStreamMapper } from './stream.mjs';
import { snapshot, diffSnapshots } from './snapshot.mjs';
import { renderClaudeMd } from './claude-md.mjs';

export const ALLOWED_TOOLS = ['Read', 'Glob', 'Grep', 'Edit(./**)', 'Write(./**)', 'Bash(npm run build:wasm*)'];
export const AVAILABLE_TOOLS = 'Read,Edit,Write,Glob,Grep,Bash';
const SESSIONS_FILE = path.join('.e32', 'chat-sessions.json');
const DEFAULT_TIMEOUT_MS = 20 * 60 * 1000;
const KILL_GRACE_MS = 2000;
export const SYSTEM_APPEND = 'You are working on an esp32_dev app (an ESP32 game/app written against e32.h) from the ' +
  'esp32_dev IDE chat panel. Follow ./CLAUDE.md in this folder (read it first if it is not already in your ' +
  'context). Only edit files inside this folder. The user sees the emulator update when files change.';

/** The argv (after the binary) for one run. Exported for tests and the server's /api/health docs. */
export function claudeArgs({ sessionId } = {}) {
  const args = [
    '-p',
    '--output-format', 'stream-json',
    '--verbose',
    '--include-partial-messages',
    '--permission-mode', 'dontAsk',
    '--setting-sources', 'project,local',
    '--strict-mcp-config',
    '--tools', AVAILABLE_TOOLS,
    '--append-system-prompt', SYSTEM_APPEND,
    '--allowedTools', ...ALLOWED_TOOLS,
  ];
  if (sessionId) args.push('--resume', sessionId);
  return args;
}

function err(code, message) {
  return Object.assign(new Error(message), { code });
}

function childEnv(env) {
  const e = { ...process.env, ...(env || {}) };
  // Don't let the child think it is nested inside another Claude Code session.
  for (const k of ['CLAUDECODE', 'CLAUDE_CODE_ENTRYPOINT', 'CLAUDE_CODE_SSE_PORT']) delete e[k];
  return e;
}

export function createChat({ root, projectDir, emit, claudeBin = 'claude', env, timeoutMs = DEFAULT_TIMEOUT_MS } = {}) {
  if (typeof projectDir !== 'function') throw new TypeError('createChat: projectDir(name) is required');
  if (typeof emit !== 'function') throw new TypeError('createChat: emit(event) is required');
  const runs = new Map();       // runId -> run
  const byProject = new Map();  // project -> runId
  let counter = 0;
  const runPrefix = Date.now().toString(36);

  // ---- sessions persistence: <project>/.e32/chat-sessions.json ----
  function sessionsPath(project) { return path.join(projectDir(project), SESSIONS_FILE); }
  function loadSessions(project) {
    try {
      const data = JSON.parse(fs.readFileSync(sessionsPath(project), 'utf8'));
      return Array.isArray(data.sessions) ? data.sessions : [];
    } catch { return []; }
  }
  function saveSession(project, sessionId, message) {
    const file = sessionsPath(project);
    const list = loadSessions(project);
    const now = Date.now();
    let s = list.find((x) => x.sessionId === sessionId);
    if (!s) { s = { sessionId, started: now }; list.push(s); }
    s.lastMessage = String(message).slice(0, 200);
    s.updated = now;
    list.sort((a, b) => (b.updated || b.started) - (a.updated || a.started));
    fs.mkdirSync(path.dirname(file), { recursive: true });
    const tmp = `${file}.${process.pid}.tmp`;
    fs.writeFileSync(tmp, JSON.stringify({ version: 1, sessions: list.slice(0, 50) }, null, 2) + '\n');
    fs.renameSync(tmp, file);
  }

  function killTree(child, signal) {
    if (!child || child.exitCode !== null || child.signalCode !== null) return;
    try { process.kill(-child.pid, signal); } catch {
      try { child.kill(signal); } catch { /* gone */ }
    }
  }

  function finish(run, { code, signal, spawnError }) {
    if (run.done) return;
    run.done = true;
    clearTimeout(run.timer);
    clearTimeout(run.killTimer);
    run.mapper.end();
    runs.delete(run.runId);
    if (byProject.get(run.project) === run.runId) byProject.delete(run.project);

    let filesChanged = [];
    try { filesChanged = diffSnapshots(run.before, snapshot(run.dir)); } catch { /* project vanished */ }

    const st = run.mapper.state;
    const sessionId = st.sessionId || run.sessionIdIn || null;
    const ev = { type: 'chat.done', runId: run.runId, project: run.project, sessionId, ok: false, filesChanged };
    if (run.stopped) {
      ev.stopped = true;
      if (run.timedOut) ev.error = `timed out after ${Math.round(timeoutMs / 1000)} s`;
    } else if (spawnError) {
      ev.error = spawnError.code === 'ENOENT' ? `claude binary not found (${claudeBin})` : String(spawnError.message || spawnError);
      ev.code = spawnError.code === 'ENOENT' ? 'TOOL_MISSING' : 'FAILED';
    } else if (st.result) {
      ev.ok = st.result.ok; // trust the result line over the exit code
      if (st.result.error) ev.error = st.result.error;
    } else {
      const tail = run.stderr.trim().split('\n').slice(-5).join('\n');
      ev.error = `claude exited (${signal || `code ${code}`}) without a result` + (tail ? `: ${tail}` : '');
    }
    if (st.result && st.result.costUsd !== undefined) ev.costUsd = st.result.costUsd;
    if (sessionId) {
      try { saveSession(run.project, sessionId, run.message); } catch { /* non-fatal */ }
    }
    emit(ev);
  }

  function start({ project, message, sessionId } = {}) {
    if (!project || typeof project !== 'string') throw err('BAD_REQUEST', 'project is required');
    if (typeof message !== 'string' || !message.trim()) throw err('BAD_REQUEST', 'message is required');
    if (sessionId != null && (typeof sessionId !== 'string' || !/^[A-Za-z0-9_-]{1,128}$/.test(sessionId))) {
      throw err('BAD_REQUEST', 'bad sessionId');
    }
    if (byProject.has(project)) throw err('BUSY', `a chat run is already active for ${project}`);
    const dir = projectDir(project);
    if (!dir || !fs.existsSync(dir) || !fs.statSync(dir).isDirectory()) throw err('NOT_FOUND', `no project ${project}`);

    const runId = `${runPrefix}-${++counter}`;
    const run = {
      runId, project, dir, message, sessionIdIn: sessionId || null,
      before: snapshot(dir), stderr: '', stopped: false, done: false,
    };
    run.mapper = createStreamMapper(runId, (e) => emit({ ...e, project }));
    runs.set(runId, run);
    byProject.set(project, runId);

    const startEv = { type: 'chat.start', runId, project, message };
    if (sessionId) startEv.sessionId = sessionId;
    emit(startEv);

    let child;
    try {
      child = spawn(claudeBin, claudeArgs({ sessionId }), {
        cwd: dir, env: childEnv(env), stdio: ['pipe', 'pipe', 'pipe'], detached: process.platform !== 'win32',
      });
    } catch (e) {
      finish(run, { spawnError: e });
      return runId;
    }
    run.child = child;
    child.stdout.setEncoding('utf8');
    child.stderr.setEncoding('utf8');
    child.stdout.on('data', (d) => run.mapper.push(d));
    child.stderr.on('data', (d) => { run.stderr = (run.stderr + d).slice(-8000); });
    child.on('error', (e) => finish(run, { spawnError: e }));
    child.on('close', (code, signal) => finish(run, { code, signal }));
    child.stdin.on('error', () => { /* child exited before reading */ });
    child.stdin.end(message);

    if (timeoutMs > 0) {
      run.timer = setTimeout(() => { run.timedOut = true; stopRun(run); }, timeoutMs);
      run.timer.unref?.();
    }
    return runId;
  }

  function stopRun(run) {
    if (run.done) return;
    run.stopped = true;
    killTree(run.child, 'SIGTERM');
    run.killTimer = setTimeout(() => killTree(run.child, 'SIGKILL'), KILL_GRACE_MS);
    run.killTimer.unref?.();
    if (!run.child) finish(run, {});
  }

  function stop(runId) {
    const run = runs.get(runId);
    if (!run) return false;
    stopRun(run);
    return true;
  }

  function sessions(project) {
    return loadSessions(project).map(({ sessionId, started, lastMessage, updated }) => ({
      sessionId, started, lastMessage, updated,
    }));
  }

  function writeProjectClaudeMd(projectName) {
    const dir = projectDir(projectName);
    if (!root) throw err('FAILED', 'createChat: root is required for writeProjectClaudeMd');
    const text = renderClaudeMd({ root, projectName, projectDir: dir });
    fs.writeFileSync(path.join(dir, 'CLAUDE.md'), text);
  }

  function close() {
    for (const run of [...runs.values()]) stopRun(run);
  }

  return { start, stop, sessions, writeProjectClaudeMd, close };
}
