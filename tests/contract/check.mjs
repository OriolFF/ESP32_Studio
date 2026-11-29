#!/usr/bin/env node
// Phase 0 acceptance: e32.h compiles (and links with an empty backend) under em++ and the ESP32
// toolchain, and every board profile validates against boards/schema.json.
// Usage: node tests/contract/check.mjs   (exit 0 = pass)
import { execFileSync } from 'node:child_process';
import { existsSync, mkdirSync, readdirSync, readFileSync } from 'node:fs';
import { homedir, tmpdir } from 'node:os';
import { dirname, join } from 'node:path';
import { fileURLToPath } from 'node:url';
import Ajv2020 from 'ajv/dist/2020.js';

const root = join(dirname(fileURLToPath(import.meta.url)), '..', '..');
const inc = join(root, 'hal', 'include');
const out = join(tmpdir(), 'e32-contract-check');
mkdirSync(out, { recursive: true });
const hello = join(root, 'examples', 'hello', 'main.cpp');
const stub = join(root, 'tests', 'contract', 'e32_stub.c');
const warn = ['-Wall', '-Wextra', '-Werror'];

let failed = 0;
function step(name, fn) {
  try { fn(); console.log(`PASS ${name}`); }
  catch (e) { failed++; console.log(`FAIL ${name}\n${e.stderr?.toString() || e.message}`); }
}
const run = (cmd, args) => execFileSync(cmd, args, { stdio: ['ignore', 'pipe', 'pipe'] });

// 1. Board profiles
step('board profiles validate against boards/schema.json', () => {
  const ajv = new Ajv2020({ allErrors: true, strict: true, allowUnionTypes: true });
  const validate = ajv.compile(JSON.parse(readFileSync(join(root, 'boards', 'schema.json'), 'utf8')));
  const files = readdirSync(join(root, 'boards')).filter((f) => f.endsWith('.json') && f !== 'schema.json');
  if (!files.includes('fnk0114s.json')) throw new Error('boards/fnk0114s.json missing');
  for (const f of files) {
    const profile = JSON.parse(readFileSync(join(root, 'boards', f), 'utf8'));
    if (!validate(profile)) throw new Error(`${f}: ${ajv.errorsText(validate.errors)}`);
    if (`${profile.id}.json` !== f) throw new Error(`${f}: id "${profile.id}" does not match file name`);
    if (profile.partitions && !existsSync(join(root, 'boards', profile.partitions)))
      throw new Error(`${f}: partitions file ${profile.partitions} missing`);
  }
});

// 2. Emscripten
step('e32.h compiles as C with emcc', () =>
  run('emcc', ['-std=c99', '-pedantic', ...warn, '-I', inc, '-c', stub, '-o', join(out, 'stub_wasm.o')]));
step('hello + empty backend link to wasm with em++', () => {
  run('emcc', ['-std=c99', ...warn, '-I', inc, '-DE32_STUB_MAIN', '-c', stub, '-o', join(out, 'stub_main_wasm.o')]);
  run('em++', ['-std=c++17', ...warn, '-I', inc, hello, join(out, 'stub_main_wasm.o'),
    '-o', join(out, 'hello.wasm'), '-sSTANDALONE_WASM=1']);
  if (!existsSync(join(out, 'hello.wasm'))) throw new Error('hello.wasm not produced');
});

// 3. ESP32 toolchain (the one the esp32-bluepad32 4.1.0 core uses: gcc 8.4, esp-2021r2-patch5)
const xtensaDir = join(homedir(), 'Library/Arduino15/packages/esp32/tools/xtensa-esp32-elf-gcc/esp-2021r2-patch5-8.4.0/bin');
step('e32.h compiles as C with xtensa-esp32-elf-gcc', () =>
  run(join(xtensaDir, 'xtensa-esp32-elf-gcc'), ['-std=gnu99', ...warn, '-mlongcalls', '-I', inc, '-c', stub, '-o', join(out, 'stub_esp32.o')]));
step('hello compiles as C++ with xtensa-esp32-elf-g++', () =>
  run(join(xtensaDir, 'xtensa-esp32-elf-g++'), ['-std=gnu++17', ...warn, '-mlongcalls', '-I', inc, '-c', hello, '-o', join(out, 'hello_esp32.o')]));

console.log(failed ? `\n${failed} check(s) failed` : '\nall contract checks passed');
process.exit(failed ? 1 : 0);
