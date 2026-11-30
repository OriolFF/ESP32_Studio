# esp32_dev status

Last updated 2026-11-29.

| Phase | State | Evidence |
|---|---|---|
| 0 Contracts + scaffold | done | `npm run test:contract`: e32.h compiles with em++ 7.0.1 and xtensa gcc 8.4; every board profile validates |
| 1 wasm HAL + runtime | done | `tests/runtime` 11/11; save -> hot swap ~0.3 s in `runtime/demo.html`. Renderer + font shared with ESP32 in `hal/common` |
| 2 ESP32 HAL | done | On the real FNK0114S: hello 60.0 fps (render+send 5.5 ms), touch_paint 60 fps, worst case (every band changes) 26.7 fps / 37 ms; free heap ~63 KB with BT + SD. Upload (`POST /api/flash`) and restore console (`POST /api/flash/console`) work |
| 3 Server | done | `tests/server` 38/38; API edit -> wasm build events over the WebSocket |
| 4 IDE | done | `tests/web` 19/19; E2E: edit in Monaco -> new frame in ~510 ms |
| 5 Claude chat | done | `tests/chat` 12/12; E2E: "make the ball red and twice as fast" edits main.cpp, IDE + emulator update, follow-up resumes the same session |
| 6 Examples, boards, polish | done | examples arcade, ui_demo + starfall (the README tutorial game; `tests/examples` 5/5); CYD, ODROID-GO, M5Stack Core, T-Display-S3 profiles build + run in the emulator (`tests/boards`); README checked from a clean clone; README screenshots from `npm run docs:screenshots` |
| 7 Linux boards (Arduino UNO Q) | done, not on hardware | `hal/linux` (SDL2) + `boards/uno-q.json`: probe, hello and ui_demo give the same pixels as the emulator after 60 frames; all five examples built and started on arm64 Debian 13 (gcc 14, SDL2 2.32, X11) over SSH in Docker, about 2 s per upload; upload/monitor/identify through the API (`tests/linux`, `tests/server/linux.test.mjs`) |

Totals (2026-11-29): `npm test` 115 pass, 0 fail (ESP32 board builds skipped without `E32_TEST_ESP32=1`); `npm run test:e2e` 19/19 (headless Chrome).

## How to run
- IDE: `npm install && npm run dev`, open http://127.0.0.1:5178 (see README.md)
- Tests: `npm test` (add `E32_TEST_ESP32=1` for ESP32 builds of every board), `npm run test:e2e`

## Contract files (lead only)
`hal/include/e32.h`, `boards/schema.json`, `server/API.md` (also holds the seams: build scripts,
runtime JS API, chat module, chat panel, shared HAL code).

## Needs a human
- Arduino UNO Q: run an app on the real board with a monitor. Check that SDL opens the display
  (desktop session or KMS/DRM), the frame rate (`E32_FPS_LOG=1`), sound, a pad, and that the board
  appears on adb over USB. Then set `"verified": true` in `boards/uno-q.json`.
- FNK0114S: look at the screen (hello, touch_paint) and check that touch lands under the finger.
  Serial confirms they run at 60 fps, not what the picture looks like.
- Audio (DAC) has never been heard: no speaker was attached.
- The other four boards have never been on hardware (`"verified": false`). Risks: CYD touch
  direction/calibration, ODROID-GO rotation 7 (may be mirrored), M5Stack invert probe,
  T-Display-S3 bus speed and power pin.
- E2E ran in headless Chrome; the Claude-in-Chrome extension was not connected.

## Known issues
- Emulator "Realistic" mode models display SPI time only, not ESP32 CPU render time (worst
  case: estimate ~31 ms, board 37 ms).
- The emulator's heap budget counts malloc only; big static arrays don't show against it.
- Draw-list overflow logs one warning per frame while it lasts (60 lines/s).
- Copy to SD needs the console firmware running (it uses retro/tools/sdcard.py).
- Restore console flashes the retro working tree as it is (including uncommitted changes there).
- Schema additions proposed by the boards work (display.tft_rotation, display.invert_probe_pin,
  structured buttons[].adc, power_pin) are not in boards/schema.json yet; those boards pass the
  values as `-DE32_*` build_flags instead.
- API ideas from writing the examples: scaled blit, per-tile flip bits, wrapping tilemaps,
  a small tone sequencer.
- ODROID-GO and M5Stack run with display DMA off (SD shares the bus).
