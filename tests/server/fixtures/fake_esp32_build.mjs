// Fake hal/esp32/build_app.mjs for server tests.
const args = process.argv.slice(2);
const opt = (n) => { const i = args.indexOf(n); return i >= 0 ? args[i + 1] : undefined; };
if (!opt('--project') || !opt('--board') || !opt('--build-dir')) { console.error('bad args'); process.exit(2); }
console.log('Compiling sketch...');
if (args.includes('--upload')) {
  console.log(`Uploading to ${opt('--port')}`);
  console.error('Writing at 0x00010000... (100 %)');
  if (process.env.FAKE_FLASH_FAIL) { console.error('A fatal error occurred: Failed to connect'); process.exit(2); }
}
console.log(JSON.stringify({ ok: true, durationMs: 5, size: { flash: 1000, flashMax: 2000, ram: 300, ramMax: 400 } }));
