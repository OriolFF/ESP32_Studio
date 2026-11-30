// Fake esptool for server tests: `--port <p> ... flash_id` prints what a real ESP32 answers.
// E32_FAKE_ESPTOOL=fail makes it fail like a port nobody answers on.
const port = process.argv[process.argv.indexOf('--port') + 1];
if (process.env.E32_FAKE_ESPTOOL === 'fail') {
  console.log(`Serial port ${port}:\nConnecting......................................\n`);
  console.error('A fatal error occurred: Failed to connect to ESP32: No serial data received.');
  process.exit(2);
}
console.log(`esptool.py v4.8.1
Serial port ${port}:
Connecting....
Detecting chip type... ESP32
Connected to ESP32 on ${port}:
Chip type:          ESP32-D0WD-V3 (revision v3.1)
Features:           Wi-Fi, BT, Dual Core + LP Core, 240MHz, Vref calibration in eFuse, Coding Scheme None
Crystal frequency:  40MHz
MAC:                8c:94:df:4f:f3:d8
Stub flasher running.
Detected flash size: 4MB
Hard resetting via RTS pin...`);
