// Devices dialog: the boards connected over USB, what each one is, and which one the IDE uses
// for Upload / Restore console / Copy to SD / the serial monitor.
import { h } from './dom.js';
import { showModal } from './modal.js';

const short = (p) => p.replace(/^\/dev\/(cu|tty)\./, '');
const fmtMem = (b) => (b >= 1 << 30 ? `${(b / (1 << 30)).toFixed(1)} GB` : `${Math.round(b / (1 << 20))} MB`);

/** One-line description of the USB adapter behind a port. */
export function describeUsb(usb) {
  if (!usb) return 'USB serial';
  const name = usb.adapter || [usb.vendor, usb.product].filter(Boolean).join(' ') || 'USB serial';
  return `${name}${usb.vid ? ` (${usb.vid}:${usb.pid})` : ''}${usb.serial ? `, serial ${usb.serial}` : ''}`;
}

/** What the identify step found running, in words. */
export function describeRunning(r, boardName) {
  if (!r) return null;
  if (r.kind === 'e32') return `Running esp32_dev app “${r.app}”${r.boardName ? ` (${r.boardName})` : ''}`;
  if (r.kind === 'console') return `Running the retro console (${boardName(r.boardId) || r.boardId})`;
  return r.lines?.length ? `Unknown firmware: “${r.lines.at(-1).slice(0, 60)}”` : 'Unknown firmware (prints nothing at boot)';
}

/**
 * openDevicesDialog({api, current, boardName(id), currentBoard, onLog}) -> Promise<{port, boardId}|null>
 * port: the device picked; boardId: a profile that matches the firmware found on it, if any.
 */
export async function openDevicesDialog({ api, current, boardName, currentBoard, onLog }) {
  let devices = [];
  let selected = current || null;
  let error = null;
  const working = new Set(); // ports being identified
  const listEl = h('div', { class: 'device-list', role: 'radiogroup', 'aria-label': 'Connected devices' });
  const note = h('p', { class: 'muted small' },
    'Identify asks the chip what it is and reads what it prints at boot. It resets an ESP32 board, so the running app restarts. '
    + 'Linux boards (UNO Q) are listed when plugged in over USB (adb) or named in E32_LINUX_HOSTS (ssh); Identify on them restarts nothing.');

  const load = async () => {
    try { devices = await api('GET', '/api/devices'); error = null; } catch (e) { devices = []; error = e.message; }
    if (!devices.some((d) => d.path === selected)) selected = (devices.find((d) => d.likely) || devices[0])?.path || null;
    render();
  };

  const identify = async (port) => {
    working.add(port); render();
    try {
      const r = await api('POST', '/api/devices/identify', { port });
      if (!r.ok) onLog?.(`identify ${port}: ${r.error}`, 'err');
      const d = devices.find((x) => x.path === port);
      if (d) d.info = r.ok ? r : { ...(d.info || {}), error: r.error };
    } catch (e) {
      const d = devices.find((x) => x.path === port);
      if (d) d.info = { ...(d.info || {}), error: e.message };
    } finally { working.delete(port); render(); }
  };

  function render() {
    if (error) { listEl.replaceChildren(h('p', { class: 'err' }, `Could not list devices: ${error}`)); return; }
    if (!devices.length) {
      listEl.replaceChildren(h('p', { class: 'muted' }, 'No devices found. Plug the board in with a data cable, then press Refresh. '
        + 'For an Arduino UNO Q on the network, start the IDE with E32_LINUX_HOSTS=arduino@<board-name>.local.'));
      return;
    }
    listEl.replaceChildren(...devices.map((d) => {
      const info = d.info || {};
      const running = describeRunning(info.running, boardName);
      const matchId = info.running?.boardId;
      const facts = [info.chip && `${info.chip}${info.revision ? ` ${info.revision}` : ''}`, info.flashSize && `${info.flashSize} flash`, info.mac && `MAC ${info.mac}`,
        info.os, info.memory && `${fmtMem(info.memory)} RAM`].filter(Boolean).join(' · ');
      const busy = working.has(d.path);
      return h('label', { class: `device${d.path === selected ? ' selected' : ''}`, 'data-port': d.path },
        h('input', { type: 'radio', name: 'device', value: d.path, checked: d.path === selected,
          onchange: () => { selected = d.path; render(); } }),
        h('div', { class: 'device-main' },
          h('div', { class: 'device-title' },
            h('strong', {}, short(d.path)),
            d.likely ? h('span', { class: 'badge ok', title: 'Matches a board profile’s USB port pattern' }, 'board') : null,
            d.monitor ? h('span', { class: 'badge', title: 'Serial monitor open' }, 'monitor') : null,
            d.busy ? h('span', { class: 'badge warn' }, 'busy') : null),
          h('div', { class: 'muted small' }, describeUsb(d.usb)),
          facts ? h('div', { class: 'small' }, facts) : null,
          running ? h('div', { class: 'small' }, running,
            matchId && matchId !== currentBoard && boardName(matchId) ? h('span', { class: 'muted' }, ` · IDE board is ${boardName(currentBoard) || currentBoard}`) : null) : null,
          info.error ? h('div', { class: 'err small' }, info.error) : null),
        h('button', { class: 'small', type: 'button', disabled: busy || d.busy,
          title: d.linux ? 'Ask the board what it is and which app runs' : 'Read chip info and the boot log (resets the board)',
          onclick: (e) => { e.preventDefault(); identify(d.path); } }, busy ? 'Identifying…' : info.chip ? 'Identify again' : 'Identify'));
    }));
  }

  const body = h('div', {},
    h('div', { class: 'device-toolbar' },
      h('span', { class: 'muted' }, 'Pick the board to upload to and work with.'),
      h('button', { class: 'small', type: 'button', onclick: () => load() }, '↻ Refresh')),
    listEl, note);
  await load();
  const { value } = await showModal({
    title: 'Connected devices', body,
    actions: [{ label: 'Cancel', value: false },
      { label: 'Use this device', value: true, kind: 'primary',
        validate: () => (selected ? (working.size ? 'Wait for Identify to finish.' : null) : 'No device selected.') }],
  });
  if (!value || !selected) return null;
  const d = devices.find((x) => x.path === selected);
  const boardId = d?.info?.running?.boardId;
  return { port: selected, boardId: boardId && boardName(boardId) ? boardId : null };
}
