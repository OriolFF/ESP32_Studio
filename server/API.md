# esp32_dev server API (v1)

**Contract file. Changes go through the lead agent only.**

The server is Node (no framework required), started by `npm run dev`. It binds to
**127.0.0.1 only** (never `0.0.0.0`), port `E32_PORT` (default **5178**). It serves:

| Path | What |
|---|---|
| `/` | the IDE (`web/index.html` and `web/**`) |
| `/runtime/**` | the emulator runtime ES modules (`runtime/**`) |
| `/hal/include/e32.h` | the contract header (read-only, for the IDE's help/autocomplete) |
| `/vendor/monaco/**` | `node_modules/monaco-editor/min/**` (Monaco, served locally; no CDN) |
| `/boards/**` | `boards/**` (profiles, read-only) |
| `/artifacts/<project>/<board>/app.wasm` | the last good wasm build |
| `/api/**` | JSON HTTP API below |
| `/events` | WebSocket event stream below |

All JSON bodies are UTF-8 `application/json`. Errors are `{"error": "<message>", "code": "<CODE>"}`
with a 4xx/5xx status. Codes: `BAD_REQUEST`, `NOT_FOUND`, `PATH_OUTSIDE_PROJECT`, `CONFLICT`,
`BUSY` (a flash already running on that port; SD/serial while flashing), `NO_PORT`, `TOOL_MISSING`, `FAILED`.

## Projects

A project is a folder holding an app: at least `main.cpp` (more `.cpp/.c/.h` files allowed),
plus optional `assets/`, `CLAUDE.md` and `e32.json` (`{"name": "...", "board": "fnk0114s"}`).
The project's board (`e32.json`) is what auto-builds target; the IDE writes it when the user picks a board.

Project roots: `examples/<name>` (shipped samples) and `projects/<name>` (user projects,
git-ignored). Project names are unique across both roots: `^[a-z0-9][a-z0-9_-]{0,47}$`.

| Method & path | Body | Response |
|---|---|---|
| `GET /api/health` | | `{"ok": true, "version": 1, "tools": {"emcc": bool, "arduinoCli": bool, "claude": bool}}` |
| `GET /api/projects` | | `[{"name", "root": "examples"\|"projects", "board"}]` |
| `POST /api/projects` | `{"name", "from"?: "<project to copy>", "board"?}` | `201 {"name", "root": "projects"}` (copies `from`, default `hello`, and writes `CLAUDE.md`) |
| `GET /api/projects/:p` | | `{"name", "root", "board", "files": [{"path", "size", "mtime"}]}` |

### Files

Paths are relative to the project folder, `/`-separated. Any path that resolves outside the
project (`..`, absolute, symlinks out) is rejected with `400 PATH_OUTSIDE_PROJECT`. Hidden
files and `build/` are not listed.

| Method & path | Body | Response |
|---|---|---|
| `GET /api/projects/:p/files` | | `[{"path", "size", "mtime"}]` (recursive, sorted) |
| `GET /api/projects/:p/files/<path>` | | raw bytes; `Content-Type` by extension; `ETag: "<mtimeMs>-<size>"` |
| `PUT /api/projects/:p/files/<path>` | raw bytes | `{"path", "size", "mtime"}`. Creates parent dirs. Optional `If-Match: <etag>` -> `409 CONFLICT` (body includes the current `etag`) if stale. Emits `file.changed` and (if auto-build is on) schedules a wasm build. |
| `DELETE /api/projects/:p/files/<path>` | | `{"ok": true}`. Emits `file.changed` with `"deleted": true`. |
| `POST /api/projects/:p/rename` | `{"from", "to"}` | `{"ok": true}` |

The server also watches project folders on disk (`fs.watch`), so edits made by Claude or an
external editor emit `file.changed` (`source: "disk"`) and trigger the auto-build too.

### Auto-build

| Method & path | Body | Response |
|---|---|---|
| `GET /api/settings` | | `{"autoBuild": true, "debounceMs": 150, "board": "fnk0114s"}` |
| `PUT /api/settings` | partial of the above | the new settings |

When `autoBuild` is on, any change to a source file (`.c .cpp .h .hpp`) of a project schedules
`POST /build/wasm` for that project and its board, debounced by `debounceMs`.

## Boards

| Method & path | Response |
|---|---|
| `GET /api/boards` | `[{"id", "name", "target", "verified", "display": {"width", "height"}}]` (`target`: `esp32` or `linux`) |
| `GET /api/boards/:id` | the full profile JSON (`boards/<id>.json`, see `boards/schema.json`) |

## Builds

Builds run one at a time per (project, target); requests made during a build coalesce into one follow-up build whose result every caller gets. Logs stream as `build.log` events. A failed build with no parsed diagnostic carries `error` (string). Each build
gets a `buildId` (string, increasing).

### `POST /api/build/wasm`
Body `{"project", "board"?}` (board defaults to the project's, then the settings). Waits for the
build and returns:
```json
{ "ok": true, "buildId": "17", "target": "wasm", "project": "hello", "board": "fnk0114s",
  "durationMs": 640, "wasmUrl": "/artifacts/hello/fnk0114s/app.wasm?b=17",
  "diagnostics": [ { "file": "main.cpp", "line": 12, "col": 5, "severity": "error", "message": "..." } ] }
```
On a compile error `ok` is false (HTTP 200), `wasmUrl` is absent and the last good artifact is kept.
`severity` is `error`, `warning` or `note`. `file` is project-relative when the file is inside
the project, else the path as reported.

### `POST /api/build/esp32`
The board build. For a profile with `"target": "linux"` (Arduino UNO Q) it runs the Linux build
script instead: a native compile check here with SDL2 (cache dir `linux/<project>/<board>`).
Body `{"project", "board"?}`. Same response shape without `wasmUrl`, plus
`"size": {"flash": <bytes>, "flashMax": <bytes>, "ram": <bytes>, "ramMax": <bytes>}` when known.
Output goes to a per-(project, board) build dir so rebuilds are incremental.

### Diagnostics format
Both builds parse GCC/Clang style lines: `<file>:<line>:<col>: <severity>: <message>`.

## Board connection

| Method & path | Body | Response |
|---|---|---|
| `GET /api/ports` | | `[{"path": "/dev/cu.usbserial-130", "likely": true}]` (`likely` = matches a profile's `usb_port_glob`) |
| `GET /api/devices` | | Each port plus `usb` (`{vid, pid, vendor, product, serial, adapter}` or null), `info` (the last identify result or null), `busy`, `monitor`. Used by the IDE's Devices dialog. |
| `POST /api/devices/identify` | `{"port"?, "listenMs"?}` | Runs `esptool flash_id`, which resets the board, then reads its boot log for `listenMs` (default 3500). Returns `{ok, port, chip, revision, features, crystal, mac, flashSize, running}`. `running` is `{kind:"e32", boardName, boardId, app}`, `{kind:"console", boardId}` or `{kind:"unknown", lines}`. Closes and reopens an open monitor. Returns `{ok:false, error}` when the chip doesn't answer. |
| `POST /api/flash` | `{"project", "board"?, "port"?}` | Builds for ESP32 if needed, then uploads with the profile's `upload_speed`. Waits; returns `{"ok", "durationMs", "port"}`. Streams `flash.log`. Closes the serial monitor on that port first and reopens it after. |
| `POST /api/flash/console` | `{"port"?}` | Restores the retro console firmware: runs `hal/esp32/restore_console.sh --port <port>` (also `PORT=<port>` in env), which runs `retro/retro_bt/build.sh upload` (read-only use). Same response/events as `/api/flash`. |
| `POST /api/serial/open` | `{"port"?, "baud"?: 115200}` | `{"ok": true, "port"}`. Output arrives as `serial.data` events. |
| `POST /api/serial/close` | `{"port"?}` | `{"ok": true}` |
| `POST /api/serial/write` | `{"port"?, "data": "<text>"}` | `{"ok": true}` |
| `POST /api/sd/put` | `{"project", "files": ["assets/a.bin", ...], "port"?}` | Runs `retro/tools/sdcard.py put` (needs the **console firmware** on its ROM list screen). `{"ok", "output"}` |
| `GET /api/sd/ls?port=` | | `{"ok", "output"}` |

`port` defaults to the first `/dev/cu.usbserial-*`; `400 NO_PORT` if there is none.

**Linux boards** (profiles with `"target": "linux"`, e.g. the Arduino UNO Q) are listed by the same
routes, first, as `ssh:user@host` (from `E32_LINUX_HOSTS` and the profiles' `linux.ssh_host`) and
`adb:<serial>` (Linux devices on adb; Android devices are skipped), with `"linux": true`. For them:
`/api/flash` runs the Linux build script with `--upload` (sends the sources, builds on the board,
restarts the app); the serial routes follow the app's log, `~/e32/app.log` (baud ignored, writes
go nowhere); identify runs a shell script over the same connection and returns `{ok, port, chip
(the board model), os, kernel, user, memory, missing (build tools not installed), running}`
without restarting anything. `/api/flash/console` and `/api/sd/*` answer 400. Uploading an ESP32
board to a Linux device, or the reverse, answers 400.

## Claude chat

| Method & path | Body | Response |
|---|---|---|
| `POST /api/chat` | `{"project", "message", "sessionId"?}` | `202 {"runId"}`. Starts `claude -p --output-format stream-json --verbose [--resume <sessionId>]` with cwd = the project folder. One run per project at a time (`409 BUSY`). |
| `POST /api/chat/stop` | `{"runId"}` | `{"ok": true}` (kills the run; emits `chat.done` with `"stopped": true`) |
| `GET /api/chat/sessions?project=` | | `[{"sessionId", "started", "updated", "lastMessage"}]` (`started`/`updated` ms epoch; `lastMessage` = text of the last user message, max 200 chars) |

Claude is run as (message on stdin, cwd = project folder):
```
claude -p --output-format stream-json --verbose --include-partial-messages \
  --permission-mode dontAsk --setting-sources project,local --strict-mcp-config \
  --tools Read,Edit,Write,Glob,Grep,Bash --append-system-prompt "<esp32_dev app context>" \
  --allowedTools Read Glob Grep "Edit(./**)" "Write(./**)" "Bash(npm run build:wasm*)" [--resume <id>]
```
Edit/Write are confined to the project folder; anything outside the allowlist is refused (dontAsk).
The user's global Claude settings and MCP servers are not loaded.

## WebSocket `/events`

Server -> client JSON messages, one per frame, all with `"type"` and `"ts"` (ms epoch).
Clients receive every event; filter by `project`. Client -> server messages are optional:
`{"type": "ping"}` -> `{"type": "pong"}`.

| type | fields |
|---|---|
| `hello` | `version`, `settings` (sent on connect) |
| `file.changed` | `project`, `path`, `source`: `"api"`\|`"disk"`, `deleted`?, `mtime`? |
| `build.start` | `buildId`, `target`: `"wasm"`\|`"esp32"`, `project`, `board`, `reason`: `"api"`\|`"auto"` |
| `build.log` | `buildId`, `project`, `target`, `stream`: `"stdout"`\|`"stderr"`, `line` |
| `build.done` | the full build response (see `POST /api/build/wasm`) |
| `flash.start` / `flash.log` / `flash.done` | `flashId`, `project`?, `port`, `line` (log), `ok`/`durationMs`/`error` (done) |
| `serial.data` | `port`, `text` (decoded UTF-8, may contain partial lines) |
| `serial.closed` | `port`, `reason` |
| `chat.start` | `runId`, `project`, `message`, `sessionId`? |
| `chat.delta` | `runId`, `text` (assistant text, streamed) |
| `chat.tool` | `runId`, `toolUseId`, `name`, `input` |
| `chat.tool_result` | `runId`, `toolUseId`, `ok`, `summary` (first ~500 chars) |
| `chat.done` | `runId`, `sessionId`, `ok`, `stopped`?, `error`?, `code`? (`TOOL_MISSING`\|`FAILED`), `filesChanged`: `[{"path", "added", "removed", "created"?, "deleted"?}]`, `costUsd`? |

Every `chat.*` event also carries `project`.

---

## Seams between parts (not HTTP, but part of this contract)

### wasm build script (owned by `hal/wasm`, called by the server and `npm run build:wasm`)
```
node hal/wasm/build_app.mjs --project <dir> --board <boards/x.json> --out <dir> [--json]
```
- Compiles every `.c/.cpp` in the project (not `build/`) with `em++`, links the precompiled HAL
  library (`hal/wasm/build/libe32.a`, built on demand), writes `<out>/app.wasm` (and any glue
  the runtime needs, e.g. `<out>/app.js`, which the server serves next to it).
- Defines `E32_BOARD_W`, `E32_BOARD_H`, `E32_BOARD_FRAMEBUFFER` (0 or 1, the profile's `hal.framebuffer`) and `E32_TARGET_WASM_BUILD=1` (the Linux and ESP32 builds define the same board macros).
- Prints compiler output (GCC-style diagnostics) on stderr. Exit code 0 = success.
- `--json`: last stdout line is `{"ok", "durationMs", "outputs": [...]}`.
- With no `--project`, uses `$INIT_CWD` (so `npm run build:wasm` works from inside a project).

### ESP32 build script (owned by `hal/esp32`, called by the server)
```
node hal/esp32/build_app.mjs --project <dir> --board <boards/x.json> --build-dir <dir> [--upload --port <p>] [--json] [--define NAME[=V]]... [--clean]
```
- Generates a sketch (`app_main.ino` template + the project sources + the HAL) in
  `<build-dir>/sketch`, compiles it with the profile's `arduino_fqbn`, `build_flags`, `opt_flags`,
  `link_flags`, `partitions`; with `--upload` also uploads at `upload_speed`.
- Same stderr/exit-code/`--json` conventions; `--json` adds `"size"` as in `POST /api/build/esp32`.
- `--define E32_FPS_LOG` makes the HAL print fps / render time / free heap once per second.

### Linux build script (owned by `hal/linux`, called by the server for `"target": "linux"`)
```
node hal/linux/build_app.mjs --project <dir> --board <boards/x.json> --build-dir <dir> [--upload --port ssh:user@host|adb:<serial>] [--json] [--define NAME[=V]]...
```
- Stages `e32.h`, `hal/common`, `hal/linux/src`, a generated `e32_board.h` and the project in
  `<build-dir>/stage` with a generated Makefile (incremental, `-MMD`).
- Without `--upload`: `make` here with the host compiler and `sdl2-config`; the program is
  `<build-dir>/out/app`. With `--upload`: tars the stage to the board, syncs it into
  `~/e32/apps/<app>/src` (only changed files, so `make` stays incremental), builds there, stops
  the app in `~/e32/app.pid` and starts the new one with its output in `~/e32/app.log`.
- Compiler paths are rewritten to the project / `hal/` paths. Same stderr/exit-code/`--json`
  conventions as the ESP32 script (no `size`; `outputs` is the board path after an upload).

### Shared HAL code
`hal/common/` (draw list + band renderer `e32_render.c`, the e32.h drawing functions, the 6x8
font) is compiled into every backend (wasm, ESP32, Linux), so the emulator and the boards draw
identical pixels.
Macro names starting with `E32_BOARD_`, `E32_SCREEN_`, `E32_DISPLAY_`, `E32_TOUCH_` and
`E32_TARGET_` are reserved for the build (apps and HAL headers must not define them).

### Emulator runtime JS API (owned by `runtime/`, used by `web/` and `runtime/demo.html`)
```js
import { createEmulator } from '/runtime/e32-runtime.js';
const emu = await createEmulator({
  container,            // HTMLElement: the runtime creates and owns its <canvas> inside
  board,                // board profile object (GET /api/boards/:id)
  storageKey,           // string: IndexedDB namespace, e.g. the project name
  onLog(line) {},       // e32_log output and runtime warnings ("[e32] ..." prefix)
  onStats(stats) {},    // ~4x/s: {fps, frameMs, spiMs, heapUsed, heapLimit, drawListBytes}
  onError(err) {},      // traps / load failures
});
await emu.load(urlOrArrayBuffer); // starts the app; when already running, hot-swaps in place
emu.pause(); emu.resume(); emu.restart();
emu.setRealisticSpeed(true);      // cap FPS by the profile's estimated SPI time
emu.setScale('auto' | 1 | 2 | 3); // integer, crisp (image-rendering: pixelated)
emu.setOverlay(true);             // FPS / heap / SPI overlay on the canvas
emu.screenshot();                 // -> ImageData of the logical screen (for tests)
emu.pressButtons(mask, ms);       // inject input (tests)
emu.destroy();
```
Input mapping: arrows = d-pad, Z = A, X = B, A = X, S = Y, Q = L, W = R, Enter = Start,
Shift = Select, Escape = Menu; the Gamepad API (standard mapping); mouse on the canvas = touch.
The runtime only grabs keys while the canvas (or its container) has focus.

### Chat module (owned by `server/chat/`, mounted by the server)
```js
// server/chat/index.mjs
export function createChat({ root, projectDir, emit, claudeBin = 'claude', env }) -> {
  start({ project, message, sessionId }) -> runId,  // throws {code:'BUSY'} if that project has a run
  stop(runId) -> boolean,
  sessions(project) -> [{ sessionId, started, lastMessage }],
  writeProjectClaudeMd(projectName) -> void,       // (re)writes <project>/CLAUDE.md from the template
  close() -> void,                                  // kill all runs (server shutdown)
}
```
`projectDir(name)` returns the absolute project folder; `emit(event)` broadcasts one `/events`
message (the server adds `ts`). The server owns HTTP routing for `/api/chat*` and calls these.
Tests can set `claudeBin` to a fake script that prints canned stream-json.

### Chat panel (owned by `web/chat/`, mounted by the IDE in `web/`)
Served at `/chat/chat-panel.js` (since `web/**` is served at `/`); import it with a relative path.
```js
// web/chat/chat-panel.js
export function mountChatPanel(element, {
  getProject,     // () => current project name
  api,            // async (method, path, body?) => parsed JSON (throws on error)
  events,         // { on(type, fn) -> unsubscribe }  ('*' = every event)
}) -> { destroy() }
```
The IDE refreshes open editor buffers itself on `file.changed`; the chat panel only renders.
Styles live in `web/chat/chat-panel.css` (the IDE links it). The panel dispatches a bubbling
`e32-open-file` CustomEvent (`detail: {project, path}`) when a changed file is clicked; the IDE opens it.
