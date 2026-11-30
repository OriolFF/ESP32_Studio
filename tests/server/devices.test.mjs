// Devices dialog backend: USB/ioreg parsing, esptool and boot-log parsing, /api/devices and
// /api/devices/identify against fake ports and a fake esptool (never the real hardware).
import { test, before, after, describe } from 'node:test';
import assert from 'node:assert/strict';
import path from 'node:path';
import { startServer } from './helpers.mjs';
import { parseIoreg, parseEsptool, parseBootLog, adapterName } from '../../server/devices.mjs';

// Trimmed real `ioreg -r -c IOUSBHostDevice -l -w0` output: a hub with a CH340 behind it.
const IOREG = `+-o USB2.1 Hub@00100000  <class IOUSBHostDevice, id 0x1000bbb0e, registered, matched, active, busy 0 (591 ms), retain 37>
  | {
  |   "idProduct" = 1552
  |   "USB Product Name" = "USB2.1 Hub"
  |   "USB Vendor Name" = "GenesysLogic"
  |   "idVendor" = 1507
  | }
  |
  +-o USB Serial@00110000  <class IOUSBHostDevice, id 0x1000bbb2a, registered, matched, active, busy 0 (12 ms), retain 30>
  | | {
  | |   "idProduct" = 29987
  | |   "USB Product Name" = "USB Serial"
  | |   "idVendor" = 6790
  | | }
  | |
  | +-o AppleUSBCHCOM  <class IOUserSerial, id 0x1000bbb33, registered, matched, active, busy 0 (5 ms), retain 7>
  |   +-o IOSerialBSDClient  <class IOSerialBSDClient, id 0x1000bbb36, registered, matched, active, busy 0 (0 ms), retain 6>
  |         {
  |           "IOCalloutDevice" = "/dev/cu.usbserial-110"
  |         }
  |
  +-o CP2102 USB to UART Bridge Controller@00120000  <class IOUSBHostDevice, id 0x1000bbb40, registered, matched, active, busy 0 (9 ms), retain 30>
    | {
    |   "idProduct" = 60000
    |   "USB Product Name" = "CP2102 USB to UART Bridge Controller"
    |   "USB Vendor Name" = "Silicon Labs"
    |   "USB Serial Number" = "0001"
    |   "idVendor" = 4292
    | }
    |
    +-o IOSerialBSDClient  <class IOSerialBSDClient, id 0x1000bbb50, registered, matched, active, busy 0 (0 ms), retain 6>
          {
            "IOCalloutDevice" = "/dev/cu.usbserial-0001"
          }
`;

describe('parsers', () => {
  test('ioreg: each port maps to the USB device above it', () => {
    const m = parseIoreg(IOREG);
    assert.deepEqual(m.get('/dev/cu.usbserial-110'), { vid: '1a86', pid: '7523', vendor: null, product: 'USB Serial', serial: null, adapter: 'WCH CH340/CH9102' });
    assert.deepEqual(m.get('/dev/cu.usbserial-0001'), { vid: '10c4', pid: 'ea60', vendor: 'Silicon Labs', product: 'CP2102 USB to UART Bridge Controller', serial: '0001', adapter: 'Silicon Labs CP210x' });
    assert.equal(m.size, 2);
  });

  test('adapter names by vendor id', () => {
    assert.equal(adapterName(0x303a, 0x1001), 'Espressif native USB');
    assert.equal(adapterName(0x1234, 1), null);
  });

  test('esptool flash_id output', () => {
    const r = parseEsptool(`Detecting chip type... ESP32\nChip type:          ESP32-D0WDQ6 (revision v1.0)\nFeatures:           Wi-Fi, BT, Dual Core\nCrystal frequency:  40MHz\nMAC:                7c:9e:bd:08:c9:04\nDetected flash size: 4MB\n`);
    assert.equal(r.chip, 'ESP32-D0WDQ6');
    assert.equal(r.revision, 'v1.0');
    assert.equal(r.mac, '7c:9e:bd:08:c9:04');
    assert.equal(r.flashSize, '4MB');
    assert.equal(r.crystal, '40MHz');
    // esptool 4.x wording
    assert.equal(parseEsptool('Chip is ESP32-S3 (QFN56) (revision v0.2)\nMAC: 34:85:18:00:00:01').chip, 'ESP32-S3 (QFN56)');
  });

  test('boot logs: esp32_dev app, retro console, unknown', () => {
    assert.deepEqual(parseBootLog('entry 0x400805f0\n[e32] Freenove FNK0114S (fnk0114s), app "starfall", 480x320, E32 API 1\n'),
      { kind: 'e32', boardName: 'Freenove FNK0114S', boardId: 'fnk0114s', app: 'starfall' });
    assert.equal(parseBootLog('ESP reset reason: 1\nInitializing SD...').kind, 'console');
    assert.deepEqual(parseBootLog('ets Jun  8 2016 00:22:57\nrst:0x1 (POWERON_RESET)\nentry 0x400806a8\n'), { kind: 'unknown', lines: [] });
    assert.deepEqual(parseBootLog('entry 0x1\nhello world\n').lines, ['hello world']);
  });
});

describe('API with a fake board', () => {
  let s, port, ev;
  before(async () => {
    s = await startServer({ fakePorts: ['tty.fake-1', 'tty.fake-2'],
      env: { E32_FAKE_BOOT: '[e32] Freenove FNK0114S (fnk0114s), app "starfall", 480x320, E32 API 1' } });
    port = path.join(s.devDir, 'tty.fake-1');
    ev = await s.events();
  });
  after(async () => { await s?.stop(); });

  test('GET /api/devices lists every port, not identified yet', async () => {
    const r = await s.api('GET', '/api/devices');
    assert.equal(r.status, 200);
    assert.deepEqual(r.body.map((d) => d.path), [port, path.join(s.devDir, 'tty.fake-2')]);
    for (const d of r.body) {
      assert.equal(d.info, null);
      assert.equal(d.busy, false);
      assert.equal(d.monitor, false);
      assert.ok('usb' in d);
    }
  });

  test('identify reads the chip and the running app, and remembers it', async () => {
    const r = await s.api('POST', '/api/devices/identify', { port });
    assert.equal(r.status, 200, JSON.stringify(r.body));
    assert.equal(r.body.ok, true);
    assert.equal(r.body.chip, 'ESP32-D0WD-V3');
    assert.equal(r.body.mac, '8c:94:df:4f:f3:d8');
    assert.deepEqual(r.body.running, { kind: 'e32', boardName: 'Freenove FNK0114S', boardId: 'fnk0114s', app: 'starfall' });
    const list = (await s.api('GET', '/api/devices')).body;
    assert.equal(list[0].info.chip, 'ESP32-D0WD-V3');
    assert.equal(list[1].info, null);
  });

  test('identify closes an open monitor and reopens it', async () => {
    await s.api('POST', '/api/serial/open', { port });
    await ev.waitFor((e) => e.type === 'serial.data' && e.text.includes('boot'));
    ev.clear();
    const r = await s.api('POST', '/api/devices/identify', { port, listenMs: 300 });
    assert.equal(r.body.ok, true);
    const closed = await ev.waitFor((e) => e.type === 'serial.closed');
    assert.equal(closed.reason, 'identify');
    await ev.waitFor((e) => e.type === 'serial.data' && e.text.includes('boot'));
    assert.deepEqual((await s.api('GET', '/api/serial')).body, [{ port, baud: 115200 }]);
    await s.api('POST', '/api/serial/close', { port });
  });

  test('identify refuses a port that is not detected', async () => {
    const r = await s.api('POST', '/api/devices/identify', { port: '/dev/cu.usbserial-110' });
    assert.equal(r.body.code, 'NO_PORT');
  });
});

describe('identify when the chip does not answer', () => {
  let s;
  before(async () => { s = await startServer({ fakePorts: ['tty.fake-1'], env: { E32_FAKE_ESPTOOL: 'fail' } }); });
  after(async () => { await s?.stop(); });

  test('returns ok:false with the esptool error', async () => {
    const r = await s.api('POST', '/api/devices/identify', {});
    assert.equal(r.status, 200);
    assert.equal(r.body.ok, false);
    assert.match(r.body.error, /Failed to connect/);
  });
});
