// Fake hal/wasm/build_app.mjs for server tests. Same CLI as the real one (server/API.md).
// main.cpp containing BUILD_ERROR -> GCC-style error + exit 1; BUILD_WARN -> warning, still ok.
// FAKE_BUILD_DELAY_MS delays the build; FAKE_BUILD_LOG gets one line appended per build.
import fs from 'node:fs';
import path from 'node:path';
const args = process.argv.slice(2);
const opt = (n) => { const i = args.indexOf(n); return i >= 0 ? args[i + 1] : undefined; };
const project = opt('--project'), board = opt('--board'), out = opt('--out');
if (!project || !board || !out || !args.includes('--json')) { console.error('bad args: ' + args.join(' ')); process.exit(2); }
JSON.parse(fs.readFileSync(board, 'utf8'));
if (process.env.FAKE_BUILD_LOG) fs.appendFileSync(process.env.FAKE_BUILD_LOG, `${path.basename(project)} start ${Date.now()}\n`);
const delay = Number(process.env.FAKE_BUILD_DELAY_MS || 0);
if (delay) await new Promise((r) => setTimeout(r, delay));
const src = fs.readFileSync(path.join(project, 'main.cpp'), 'utf8');
console.log('em++ main.cpp');
const t0 = Date.now();
if (src.includes('BUILD_ERROR')) {
  console.error(`${path.join(project, 'main.cpp')}:3:5: error: use of undeclared identifier 'oops'`);
  console.error(`    3 |     oops();`);
  console.error(`/opt/emsdk/system/include/foo.h:10:2: note: declared here`);
  console.log(JSON.stringify({ ok: false, durationMs: Date.now() - t0, outputs: [] }));
  process.exit(1);
}
if (src.includes('BUILD_WARN')) console.error(`main.cpp:1:1: warning: something odd [-Wfake]`);
fs.mkdirSync(out, { recursive: true });
fs.writeFileSync(path.join(out, 'app.wasm'), Buffer.from([0, 0x61, 0x73, 0x6d, 1, 0, 0, 0]));
fs.writeFileSync(path.join(out, 'app.js'), `// glue ${src.length}\n`);
console.log(JSON.stringify({ ok: true, durationMs: Date.now() - t0, outputs: ['app.wasm', 'app.js'] }));
