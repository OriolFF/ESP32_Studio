// Talking to a Linux board (Arduino UNO Q) over SSH or adb.
//
// A device is a string, used by the IDE wherever a serial port path goes:
//   ssh:<user@host>       e.g. ssh:arduino@uno-q.local  (key auth; BatchMode, so never a password prompt)
//   adb:<serial>          a board on USB, as `adb devices` lists it
//
//   exec(device, script, {onLine, stdin})  run a POSIX sh script on the board
//   put(device, localFile, remotePath)     copy one file to the board
//   followArgs(device, script)             [cmd, args] of a long-running remote command (log tail)
//
// Environment:
//   E32_SSH       ssh binary (default ssh);  E32_SSH_OPTS  extra ssh options, space separated
//                 (e.g. "-i ~/.ssh/unoq_ed25519 -p 2222")
//   E32_ADB       adb binary (default: adb on PATH, else the Android SDK's platform-tools)
import { spawn, spawnSync } from 'node:child_process';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';

const SSH_RE = /^ssh:([A-Za-z0-9._-]+@)?[A-Za-z0-9._:\-[\]%]+$/;
const ADB_RE = /^adb:[A-Za-z0-9._:-]+$/;

export function isLinuxDevice(dev) { return typeof dev === 'string' && (SSH_RE.test(dev) || ADB_RE.test(dev)); }

export function parseDevice(dev) {
  if (typeof dev !== 'string') throw new Error('device must be a string');
  if (SSH_RE.test(dev)) return { kind: 'ssh', host: dev.slice(4) };
  if (ADB_RE.test(dev)) return { kind: 'adb', serial: dev.slice(4) };
  throw new Error(`not a Linux device: ${dev} (expected ssh:user@host or adb:<serial>)`);
}

const expandHome = (s) => (s.startsWith('~/') ? path.join(os.homedir(), s.slice(2)) : s);

function sshOpts(env = process.env) {
  const extra = (env.E32_SSH_OPTS || '').split(/\s+/).filter(Boolean).map(expandHome);
  return ['-o', 'BatchMode=yes', '-o', 'ConnectTimeout=8', '-o', 'ServerAliveInterval=10', ...extra];
}

export function adbPath(env = process.env) {
  if (env.E32_ADB) return env.E32_ADB;
  for (const dir of (env.PATH || '').split(path.delimiter)) {
    if (dir && fs.existsSync(path.join(dir, 'adb'))) return path.join(dir, 'adb');
  }
  const sdk = env.ANDROID_HOME || env.ANDROID_SDK_ROOT ||
    path.join(os.homedir(), process.platform === 'darwin' ? 'Library/Android/sdk' : 'Android/Sdk');
  const p = path.join(sdk, 'platform-tools', 'adb');
  return fs.existsSync(p) ? p : null;
}

/** [cmd, args] that run `script` with sh on the device. */
export function shellArgs(dev, script, env = process.env) {
  const d = parseDevice(dev);
  if (d.kind === 'ssh') return [env.E32_SSH || 'ssh', [...sshOpts(env), d.host, 'sh', '-c', shQuote(script)]];
  const adb = adbPath(env);
  if (!adb) throw new Error('adb not found (install Android platform-tools or set E32_ADB)');
  return [adb, ['-s', d.serial, 'shell', 'sh', '-c', shQuote(script)]];
}

/** Long-running remote command (e.g. a log tail); -tt so the remote side ends when we hang up. */
export function followArgs(dev, script, env = process.env) {
  const d = parseDevice(dev);
  if (d.kind === 'ssh') return [env.E32_SSH || 'ssh', [...sshOpts(env), '-tt', d.host, 'sh', '-c', shQuote(script)]];
  return shellArgs(dev, script, env);
}

/** Single-quote for sh. */
export function shQuote(s) { return `'${String(s).replace(/'/g, `'\\''`)}'`; }

/**
 * Run a script on the device. Resolves {code, output}; output lines also go to onLine(stream, line).
 * Never rejects (spawn errors resolve with code -1).
 */
export function exec(dev, script, { env = process.env, onLine, stdinFile, timeoutMs, registry } = {}) {
  return new Promise((resolve) => {
    let cmd, args;
    try { [cmd, args] = shellArgs(dev, script, env); } catch (e) { onLine?.('stderr', e.message); resolve({ code: -1, output: e.message }); return; }
    const child = spawn(cmd, args, { env, stdio: [stdinFile ? 'pipe' : 'ignore', 'pipe', 'pipe'] });
    registry?.add(child);
    const lines = [];
    const timer = timeoutMs ? setTimeout(() => { lines.push(`[e32] timed out after ${timeoutMs} ms`); child.kill('SIGKILL'); }, timeoutMs) : null;
    const split = (stream) => {
      let buf = '';
      return {
        data: (d) => {
          buf += d;
          let i;
          while ((i = buf.search(/\r?\n/)) >= 0) {
            const line = buf.slice(0, i);
            buf = buf.slice(buf[i] === '\r' ? i + 2 : i + 1);
            lines.push(line);
            onLine?.(stream, line);
          }
        },
        end: () => { if (buf) { lines.push(buf); onLine?.(stream, buf); buf = ''; } },
      };
    };
    const o = split('stdout'), e = split('stderr');
    child.stdout.setEncoding('utf8').on('data', o.data);
    child.stderr.setEncoding('utf8').on('data', e.data);
    if (stdinFile) {
      child.stdin.on('error', () => {});
      fs.createReadStream(stdinFile).on('error', () => child.stdin.end()).pipe(child.stdin);
    }
    let done = false;
    const finish = (code) => {
      if (done) return;
      done = true;
      clearTimeout(timer);
      registry?.delete(child);
      o.end(); e.end();
      resolve({ code, output: lines.join('\n') });
    };
    child.on('error', (err) => { lines.push(err.message); onLine?.('stderr', err.message); finish(-1); });
    child.on('close', (code, signal) => finish(code ?? (signal ? -1 : 0)));
  });
}

/** Copy a local file to the device (ssh: cat over the connection; adb: adb push). */
export async function put(dev, localFile, remotePath, opts = {}) {
  const d = parseDevice(dev);
  if (d.kind === 'ssh') return exec(dev, `cat > ${shQuote(remotePath)}`, { ...opts, stdinFile: localFile });
  const adb = adbPath(opts.env);
  if (!adb) return { code: -1, output: 'adb not found' };
  return new Promise((resolve) => {
    const child = spawn(adb, ['-s', d.serial, 'push', localFile, remotePath], { env: opts.env || process.env, stdio: ['ignore', 'pipe', 'pipe'] });
    let out = '';
    child.stdout.on('data', (x) => { out += x; });
    child.stderr.on('data', (x) => { out += x; });
    child.on('error', (e) => resolve({ code: -1, output: e.message }));
    child.on('close', (code) => resolve({ code: code ?? -1, output: out }));
  });
}

// ---------------------------------------------------------------------------------------------
// Discovery

let adbCache = { at: 0, list: [] };
const adbKind = new Map(); // serial -> 'linux' | 'android'

/**
 * Linux boards on adb (UNO Q over USB). Android phones on the same adb are skipped: each new
 * serial is probed once for /etc/os-release. Cached for 2 s; cheap enough for every port listing.
 */
export function listAdbLinux(env = process.env) {
  if (Date.now() - adbCache.at < 2000) return adbCache.list;
  const adb = adbPath(env);
  let list = [];
  if (adb) {
    const r = spawnSync(adb, ['devices'], { encoding: 'utf8', timeout: 3000 });
    const serials = r.status === 0
      ? r.stdout.split('\n').slice(1).map((l) => l.trim().split(/\s+/)).filter((p) => p[1] === 'device').map((p) => p[0])
      : [];
    for (const s of serials) {
      if (!/^[A-Za-z0-9._:-]+$/.test(s)) continue;
      if (!adbKind.has(s)) {
        const p = spawnSync(adb, ['-s', s, 'shell', 'cat /etc/os-release 2>/dev/null; getprop ro.build.version.sdk 2>/dev/null'], { encoding: 'utf8', timeout: 4000 });
        const out = p.stdout || '';
        adbKind.set(s, /^ID=/m.test(out) && !/^\d+\s*$/m.test(out) ? 'linux' : 'android');
      }
      if (adbKind.get(s) === 'linux') list.push(`adb:${s}`);
    }
  }
  adbCache = { at: Date.now(), list };
  return list;
}

/** SSH devices from $E32_LINUX_HOSTS (comma separated, user@host) and the profiles' linux.ssh_host. */
export function listSshHosts(profiles = [], env = process.env) {
  const hosts = new Set();
  for (const h of (env.E32_LINUX_HOSTS || '').split(',').map((s) => s.trim()).filter(Boolean)) hosts.add(h.startsWith('ssh:') ? h : `ssh:${h}`);
  for (const p of profiles) if (typeof p?.linux?.ssh_host === 'string' && p.linux.ssh_host) hosts.add(`ssh:${p.linux.ssh_host}`);
  return [...hosts].filter((h) => SSH_RE.test(h));
}
