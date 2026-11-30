// Device details for the IDE's Devices dialog: which USB adapter sits behind each serial port,
// what ESP32 chip answers on it (esptool), and what firmware it boots (its serial log).
// The parsers are pure functions so they can be tested without hardware.
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import { spawnSync } from 'node:child_process';

// USB-to-serial chips seen on ESP32 boards, by USB vendor id (and product id when it matters).
const ADAPTERS = [
  { vid: 0x1a86, name: 'WCH CH340/CH9102' },
  { vid: 0x10c4, name: 'Silicon Labs CP210x' },
  { vid: 0x0403, name: 'FTDI' },
  { vid: 0x303a, name: 'Espressif native USB' },
];
export function adapterName(vid, pid) {
  const a = ADAPTERS.find((x) => x.vid === vid && (x.pid === undefined || x.pid === pid));
  return a ? a.name : null;
}

/**
 * Parse `ioreg -r -c IOUSBHostDevice -l -w0` (macOS) into Map(callout path -> usb info).
 * Each serial port node ("IOCalloutDevice") belongs to the nearest USB device above it.
 */
export function parseIoreg(text) {
  const out = new Map();
  const stack = []; // {col, props}
  for (const line of text.split('\n')) {
    const node = /^([ |]*)\+-o (.+?)\s+<class (\w+)/.exec(line);
    if (node) {
      const col = node[1].length;
      while (stack.length && stack.at(-1).col >= col) stack.pop();
      stack.push({ col, cls: node[3], props: {} });
      continue;
    }
    const prop = /^[ |]*"([^"]+)" = (.*)$/.exec(line);
    if (!prop || !stack.length) continue;
    const [, key, raw] = prop;
    const val = raw.startsWith('"') ? raw.slice(1, -1) : /^\d+$/.test(raw) ? Number(raw) : raw;
    stack.at(-1).props[key] = val;
    if (key === 'IOCalloutDevice' && typeof val === 'string') {
      const dev = [...stack].reverse().find((n) => n.cls === 'IOUSBHostDevice' && n.props.idVendor !== undefined);
      if (dev) out.set(val, usbInfo(dev.props));
    }
  }
  return out;
}

function usbInfo(p) {
  const vid = p.idVendor, pid = p.idProduct;
  const hex = (n) => (typeof n === 'number' ? n.toString(16).padStart(4, '0') : null);
  return {
    vid: hex(vid), pid: hex(pid),
    vendor: p['USB Vendor Name'] || null,
    product: p['USB Product Name'] || null,
    serial: p['USB Serial Number'] || null,
    adapter: adapterName(vid, pid),
  };
}

/** Linux: /sys/class/tty/<name>/device -> the USB interface; its parent holds idVendor etc. */
function linuxUsb(port) {
  try {
    let dir = fs.realpathSync(`/sys/class/tty/${path.basename(port)}/device`);
    for (let i = 0; i < 4 && dir !== '/'; i++, dir = path.dirname(dir)) {
      const f = (n) => { try { return fs.readFileSync(path.join(dir, n), 'utf8').trim(); } catch { return null; } };
      const vid = f('idVendor');
      if (vid) {
        return { vid, pid: f('idProduct'), vendor: f('manufacturer'), product: f('product'), serial: f('serial'),
          adapter: adapterName(parseInt(vid, 16), parseInt(f('idProduct') || '0', 16)) };
      }
    }
  } catch {}
  return null;
}

/** usb info for each of the given ports (null when unknown). Cheap enough to call per request. */
export function readUsbInfo(ports) {
  const res = new Map();
  if (process.platform === 'darwin') {
    const r = spawnSync('ioreg', ['-r', '-c', 'IOUSBHostDevice', '-l', '-w0'], { encoding: 'utf8', timeout: 3000, maxBuffer: 32 * 1024 * 1024 });
    const map = r.status === 0 ? parseIoreg(r.stdout) : new Map();
    // /dev/tty.X and /dev/cu.X are the same device.
    for (const p of ports) res.set(p, map.get(p) || map.get(p.replace('/dev/tty.', '/dev/cu.')) || null);
  } else if (process.platform === 'linux') {
    for (const p of ports) res.set(p, linuxUsb(p));
  }
  return res;
}

/** esptool: $E32_ESPTOOL, else the newest one installed by arduino-cli, else esptool(.py) on PATH. */
export function findEsptool(env = process.env) {
  if (env.E32_ESPTOOL) return env.E32_ESPTOOL;
  const base = path.join(os.homedir(), process.platform === 'darwin' ? 'Library/Arduino15' : '.arduino15', 'packages');
  const found = [];
  try {
    for (const pkg of fs.readdirSync(base)) {
      const dir = path.join(base, pkg, 'tools', 'esptool_py');
      let vers = [];
      try { vers = fs.readdirSync(dir); } catch { continue; }
      for (const v of vers) {
        for (const exe of ['esptool', 'esptool.py']) {
          const f = path.join(dir, v, exe);
          if (fs.existsSync(f)) { found.push({ f, v }); break; }
        }
      }
    }
  } catch {}
  const num = (v) => v.split(/[.-]/).map((x) => parseInt(x, 10) || 0);
  found.sort((a, b) => { const x = num(a.v), y = num(b.v); for (let i = 0; i < 4; i++) if ((x[i] || 0) !== (y[i] || 0)) return (y[i] || 0) - (x[i] || 0); return 0; });
  return found[0]?.f || 'esptool.py';
}

/** Pull chip facts out of `esptool flash_id` output. */
export function parseEsptool(text) {
  const get = (re) => { const m = re.exec(text); return m ? m[1].trim() : null; };
  const chip = get(/Chip type:\s*(.+)/) || get(/Chip is (.+)/);
  const info = {
    chip: chip ? chip.replace(/\s*\(revision.*\)$/, '') : get(/Detecting chip type\.\.\.\s*(\S+)/),
    revision: get(/revision (v[\d.]+)/),
    features: get(/Features:\s*(.+)/),
    crystal: get(/Crystal (?:frequency|is):?\s*(.+)/),
    mac: get(/MAC:\s*([0-9a-f:]{17})/i),
    flashSize: get(/Detected flash size:\s*(\S+)/),
  };
  return info;
}

/** Recognise the firmware from its boot log: an esp32_dev app, the retro console, or unknown. */
export function parseBootLog(text) {
  const m = /\[e32\] (.+?) \(([a-z0-9_-]+)\), app "([^"]+)"/.exec(text);
  if (m) return { kind: 'e32', boardName: m[1], boardId: m[2], app: m[3] };
  if (/ESP reset reason:|Cartridge inserted|SD Card initialized at|Initializing SD\.\.\./.test(text)) return { kind: 'console', boardId: 'fnk0114s' };
  const lines = text.split(/\r?\n/).map((l) => l.trim()).filter((l) => l && !/^(ets |rst:|configsip|clk_drv|mode:|load:|entry |ho |csum|E \(\d+\)|I \(\d+\))/.test(l));
  return { kind: 'unknown', lines: lines.slice(-4) };
}
