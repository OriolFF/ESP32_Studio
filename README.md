# esp32_dev

A local web IDE for writing small C++ games and apps for ESP32 boards with a screen. You edit in
the browser, the app runs in an emulator of the board about half a second after you save,
Claude can change it from a chat panel, and **Upload** flashes it to the real board over USB.

![The esp32_dev IDE: files, the editor, the emulator running hello, and a Claude chat that just added a bounce counter](docs/img/ide.png)

*The IDE with the `hello` example. Claude was asked to "count the wall bounces and show the
count in the top right corner": it edited `main.cpp`, checked that it compiles, and the
emulator picked up the change by itself.*

| Starfall (the tutorial game below) | Glowmoth (`arcade`) | `ui_demo` | `touch_paint` |
|---|---|---|---|
| ![Starfall](docs/img/starfall.png) | ![Glowmoth](docs/img/arcade.png) | ![UI demo](docs/img/ui_demo.png) | ![Touch paint](docs/img/touch_paint.png) |

## How it works

The emulator does not emulate the ESP32's instructions. Apps are written against one small C
API, [`hal/include/e32.h`](hal/include/e32.h), and the same source is compiled twice:

- to **WebAssembly** with Emscripten, for the emulator in the browser;
- with **arduino-cli** for the real board;
- natively with **SDL2** for Linux boards like the Arduino UNO Q (built on the board itself).

Both builds share the same renderer and font (`hal/common/`), so the emulator shows the same
pixels as the board. The emulator also enforces the board's limits: screen size, heap
budget and draw-list size. It doesn't model the ESP32's CPU speed, so check speed on the
board.

## Supported boards

| Board | Screen | Input | Status | `hello` in the emulator |
|---|---|---|---|---|
| **Freenove FNK0114S** (`fnk0114s`) | 480x320 ST7796 | touch, Bluetooth pads, BOOT | **Tested on hardware**: 60 fps, about 27 fps when the whole screen changes every frame | ![](docs/img/board-fnk0114s.png) |
| ESP32-2432S028 "Cheap Yellow Display" (`cyd-2432s028`) | 320x240 ILI9341 | touch, Bluetooth pads, BOOT | Not tested on hardware | ![](docs/img/board-cyd-2432s028.png) |
| Hardkernel ODROID-GO (`odroid-go`) | 320x240 ILI9341 | d-pad, A, B, L, Select, Start, Menu; Bluetooth pads | Not tested on hardware | ![](docs/img/board-odroid-go.png) |
| M5Stack Core Basic / Gray (`m5stack-core`) | 320x240 ILI9342 | 3 buttons, Bluetooth pads | Not tested on hardware | ![](docs/img/board-m5stack-core.png) |
| LilyGO T-Display-S3 (`t-display-s3`) | 320x170 ST7789 | 2 buttons | Not tested on hardware | ![](docs/img/board-t-display-s3.png) |
| **Arduino UNO Q** (`uno-q`), Linux side | 480x320, scaled up on a monitor (USB-C video out) | keyboard, USB/Bluetooth pads, mouse or touch screen | Not tested on hardware; tested on arm64 Debian 13 (see [Arduino UNO Q](#arduino-uno-q)) | ![](docs/img/board-uno-q.png) |

Every ESP32 profile builds with arduino-cli and every profile runs in the emulator (`E32_TEST_ESP32=1 npm test`).
"Not tested on hardware" means the pins and settings come from the boards' documentation, but
no app has been flashed to one yet. The profile says `"verified": false`, and each file's
`notes` list what to check first.

Other ESP32 boards with an SPI screen that TFT_eSPI supports can be added with a JSON file: see
[Adding a board](#adding-a-board).

## Install (macOS)

| Tool | Install | Used for |
|---|---|---|
| Node 20+ | `brew install node` | the server, tests |
| Emscripten | `brew install emscripten` | the emulator build |
| arduino-cli + ESP32 core + TFT_eSPI | see below | board builds and Upload |
| Claude Code (`claude`) | see [Connect Claude](#connect-your-claude-account) | the chat panel (optional) |
| Google Chrome | | the IDE (any recent Chromium browser works) |
| python3 | preinstalled | serial monitor, SD copy |

The ESP32 toolchain, once (the emulator works without it):

```sh
brew install arduino-cli
arduino-cli config add board_manager.additional_urls https://raw.githubusercontent.com/ricardoquesada/esp32-arduino-lib-builder/master/bluepad32_files/package_esp32_bluepad32_index.json
arduino-cli core update-index
arduino-cli core install esp32-bluepad32:esp32@4.1.0     # ESP32 + Bluetooth pads (Bluepad32)
arduino-cli core install esp32:esp32                      # only for the T-Display-S3 (ESP32-S3)
arduino-cli lib install TFT_eSPI@2.5.43
```

Then:

```sh
git clone https://github.com/OriolFF/ESP32_Studio.git esp32_dev
cd esp32_dev
npm install
npm run dev
```

Open **http://127.0.0.1:5178**. The server only listens on 127.0.0.1, and `E32_PORT` picks
another port. The first build takes a few seconds while it builds the HAL library once. After
that, a save rebuilds in about 0.3 s.

## Connect your Claude account

The **Claude** panel runs [Claude Code](https://claude.com/claude-code), the `claude` command
line tool, on your machine. It uses whatever account that tool is logged in to; esp32_dev
never sees your credentials.

1. **Install Claude Code**:
   ```sh
   npm install -g @anthropic-ai/claude-code
   ```
   Other ways to install it are on the [Claude Code page](https://claude.com/claude-code).
2. **Log in once** in a terminal. Run `claude`, then choose how to sign in:
   - a **Claude subscription** (Pro or Max): chat use counts against your plan;
   - or an **Anthropic Console** account: you pay per use through API billing.

   Type `/exit` when it says you're logged in. To use an API key instead, set
   `ANTHROPIC_API_KEY` in the shell that runs `npm run dev`.
3. **Check it** with `claude -p "say hi"` in the same terminal you start esp32_dev from. Then
   start (or restart) `npm run dev`. `http://127.0.0.1:5178/api/health` shows
   `"tools": {..., "claude": true}` when the server can find the tool.

If `claude` isn't on the server's `PATH`, point to it with
`E32_CLAUDE_BIN=/full/path/to/claude npm run dev`.

**What Claude can do from the panel.** Each message runs
`claude -p` inside the project's folder with a fixed set of permissions:

- read files anywhere;
- edit and create files only inside the project folder;
- run only `npm run build:wasm`, to check that the code compiles.

It has no other shell commands, and no MCP servers or your personal Claude settings are
loaded. Each project folder gets a `CLAUDE.md` with the API and the board's limits, so Claude
knows the rules (no Arduino calls, no framebuffer, and so on).

**Sessions.** Follow-up messages continue the same Claude session, which is kept in the
project's `.e32/` folder (ignored by git). **New chat** starts over, and **Stop** cancels a
running answer. Each answer shows which files changed and its cost; with a subscription, the
cost is an estimate and the use counts against your plan.

The IDE works fully without Claude: only the chat panel needs it.

## Using the IDE

- **Project** picks an app: the samples in `examples/`, or your own in `projects/`. The **+**
  button copies a sample into `projects/<name>`, which git ignores, so your apps stay yours.
- Edit, then press **Cmd+S**. With **Auto-run** on, the server rebuilds and the emulator swaps
  in the new build without losing its place. Compiler errors show as red marks in the editor
  and in the *Problems* tab; the last good build keeps running.
- **Emulator:** click the screen to give it the keyboard. Arrows = d-pad, Z = A, X = B, A = X,
  S = Y, Q/W = L/R, Enter = Start, Shift = Select, Esc = Menu. The mouse is the touch screen, and
  a USB or Bluetooth gamepad works through the browser.
  - *Fit* scales the screen to the panel; drag the panel edges for a bigger screen.
  - *Realistic* caps the frame rate by the board's estimated display transfer time.
  - *Overlay* shows fps, heap use and draw-list use.
- **Board** switches the board profile (screen size, limits). The choice is saved in the
  project's `e32.json`.
- The bottom panel has the build output, the app's `e32_log` lines (*Emulator*), the board's
  *Serial* monitor, *Board* tool output and *Problems*.

## Build your first game

This walks through [`examples/starfall/main.cpp`](examples/starfall/main.cpp), a complete
120-line game: catch falling stars with a basket, and miss three and it's over. Open it in the
IDE, or press **+**, pick `starfall` and name your copy, so you can change it as you read.

![Starfall](docs/img/starfall.png)

### 0. The shape of every app

An app is a folder with a `main.cpp`. It includes only `e32.h` (plus standard C headers such
as `<stdio.h>`) and implements two functions:

```cpp
#include "e32.h"

void app_init(void) { }                 // once, at start
void app_frame(uint32_t dt_ms) { }      // up to 60 times a second; dt_ms = time since the last frame
```

There is no `main`, `setup` or `loop`, and you must never wait or loop inside `app_frame`. Each
frame you read input, move things by `speed * dt`, and draw **everything** again. The screen
starts every frame from the `e32_clear` colour, and nothing you drew in the last frame stays.
That's what makes the same code run on a board with no framebuffer: the HAL sends only the
parts of the screen that changed.

### 1. Art: images are `static const` arrays

```cpp
static const uint8_t STAR_PIXELS[] = {        // 8x8, 4 bits per pixel, 2 pixels per byte
    0x00, 0x01, 0x10, 0x00,
    0x00, 0x12, 0x21, 0x00,   // ... 8 rows
};
static const e32_color STAR_PALETTE[16] = { E32_BLACK, E32_YELLOW, E32_WHITE };
static const e32_image STAR = { 8, 8, E32_FMT_PAL4, 0, STAR_PIXELS, STAR_PALETTE, 0 };
```

`E32_FMT_PAL4` uses 16 colours at half a byte per pixel. The last field, `0`, makes palette
index 0 transparent. `E32_FMT_PAL8` (256 colours) and `E32_FMT_RGB565` (full colour) work the
same way. Keep image data `static const` so it stays in flash and costs no RAM. For bigger art,
draw it in any editor and convert it to an array.

### 2. State: plain static variables

```cpp
static const int MAX_STARS = 12;
struct Star { float x, y, speed; bool alive; };
static Star stars[MAX_STARS];
static float basket_x;
static int score, best, lives;
static bool playing;
```

Use fixed-size arrays rather than `malloc`/`new`: the FNK0114S has about 60 KB of heap for the
app. The emulator warns when you go over the board's budget.

### 3. Saving: `e32_file_read` / `e32_file_write`

```cpp
void app_init(void) {
    if (e32_file_read("best.bin", &best, sizeof best) != (int32_t)sizeof best) best = 0;
}
```

On the board, files live on the SD card under `/e32/<app>/`. In the browser, they live in
the browser's storage (IndexedDB), so the best score survives a reload.

### 4. Input: buttons and touch

```cpp
uint32_t held = e32_buttons();                  // buttons held now
int tx, ty;
bool touching = e32_touch(&tx, &ty);            // finger (or mouse) position
if (!playing) {
    if ((e32_buttons_pressed() & (E32_BTN_A | E32_BTN_START)) || touching) new_game();
} else {
    if (held & E32_BTN_LEFT)  basket_x -= 260 * dt;    // 260 pixels per second
    if (held & E32_BTN_RIGHT) basket_x += 260 * dt;
    if (touching) basket_x = tx - BASKET_W / 2.0f;
}
```

`e32_buttons_pressed()` gives only the buttons pressed since the last frame. That's right for
"start" or "jump"; `e32_buttons()` is right for "move while held". The same code works with
the keyboard and mouse in the emulator, and with touch, board buttons or a Bluetooth pad on
the board. Boards without touch just never report one (check with `e32_has(E32_CAP_TOUCH)`).

### 5. Update: move by time, not by frame

```cpp
const float dt = dt_ms / 1000.0f;
for (Star &s : stars) {
    if (!s.alive) continue;
    s.y += s.speed * dt;                                    // pixels per second
    if (/* touches the basket */) { s.alive = false; score++; e32_tone(880, 40); }
    else if (s.y > H) { s.alive = false; if (--lives == 0) { playing = false; /* save best */ } }
}
```

Multiplying by `dt` makes the game run at the same speed at 60 fps in the browser and at
30 fps on a busy board. `e32_tone(hz, ms)` plays a beep without waiting, and does nothing on
boards without a speaker. `e32_random()` gives random numbers.

### 6. Draw: from back to front, every frame

```cpp
e32_clear(E32_RGB(10, 12, 40));                          // background
for (const Star &s : stars)
    if (s.alive) e32_blit(&STAR, (int)s.x, (int)s.y, E32_FLIP_NONE);
e32_fill_rect((int)basket_x, basket_y, BASKET_W, BASKET_H, E32_RGB(200, 120, 40));

char line[40];
snprintf(line, sizeof line, "Score %d  Best %d", score, best);
e32_draw_text(6, 6, line, E32_WHITE, E32_NO_BG, 2);      // 6x8 font at 2x
```

Things drawn later cover things drawn earlier. Use `e32_screen_w()` and `e32_screen_h()`
instead of fixed numbers, and the game fits every board: Starfall builds and lays out
unchanged on the 320x240 and 320x170 profiles.

### 7. Try it, then put it on the board

1. Press **Cmd+S** and play in the emulator. Turn on **Overlay** to watch fps, heap and the
   draw list. Starfall uses about 300 bytes of the 16 KB draw list.
2. Ask Claude for the next step, for example: "add a red bomb that costs a life if you catch
   it", "make a star burst animation when one is caught", or "show a title screen with the
   best score".
3. Plug in the board and press **Upload** (see below).

### Where to go next

- [`examples/arcade`](examples/arcade/main.cpp) (Glowmoth) is a full game: a scrolling
  tilemap cave, sprites, lives, a high score and touch controls.
- [`examples/ui_demo`](examples/ui_demo/main.cpp) has buttons, toggles, a slider and a
  scrolling list that work by touch and by pad.
- [`e32.h`](hal/include/e32.h) is short and fully commented. The `CLAUDE.md` in each project is
  a one-page summary.

### API summary

- **Drawing:** `e32_clear`, pixels, lines, rectangles, circles, `e32_draw_text` (built-in 6x8
  font, scale 1..8), `e32_blit` and `e32_blit_region` (RGB565, 8-bit and 4-bit palette images
  with transparency and flips), `e32_draw_tilemap`, `e32_set_clip`.
- **Input:** `e32_buttons()`, `e32_buttons_pressed()`, `e32_axis()`, `e32_touch(&x, &y)`.
- **Time:** `e32_millis`, `e32_micros`, `e32_set_target_fps`, `e32_random`.
- **Storage:** `e32_file_read/write/size/remove`.
- **Audio:** `e32_tone`, `e32_play_samples` (8-bit PCM), `e32_set_volume`.
- **Board:** `e32_screen_w/h`, `e32_board_name`, `e32_has(caps)`, `e32_free_heap`.
- **Log:** `e32_log` (serial on the board, the *Emulator* tab in the IDE).

Don't use Arduino or Emscripten APIs: each works in one build and breaks the other. From a
shell inside a project folder, `npm run build:wasm` checks that the code compiles.

### Limits (FNK0114S)

| Limit | Value | What it means |
|---|---|---|
| Screen | 480x320 RGB565 | `e32_screen_w()` / `e32_screen_h()` |
| Heap | about 60 KB (63 KB measured with Bluetooth and SD up) | There's no framebuffer (it would take 300 KB). Use static arrays, and keep images `static const` so they stay in flash |
| Draw list | 16 KB per frame | About 1,000 shapes or 600 tiles. Past that, the rest of the frame is dropped and a warning is logged |
| Frame model | full redraw | Each frame starts from the `e32_clear` colour. The screen is sent in 16-row bands, and bands that didn't change are skipped |
| Speed | 60 fps for small changes; **about 27 fps** when the whole screen changes every frame | Measured on the board: the 80 MHz display bus needs about 31 ms for a full screen |

## The real board

Plug the board in by USB. It shows up as `/dev/cu.usbserial-*`, `/dev/cu.wchusbserial*`,
`/dev/cu.SLAB_USBtoUART*` or `/dev/cu.usbmodem*`.
The name can change when you replug it; the IDE picks up the new one. With several boards
plugged in, Upload asks which one to use until you pick one in **🔌 Device**.

| Button | What it does |
|---|---|
| **🔌 Device** | Lists the connected boards with their USB adapter. **Identify** shows the chip, flash size, MAC and the app it runs (it resets the board). Pick the one Upload, Restore console, Copy to SD and the serial monitor use |
| **Build for board** | Compiles the app for the board and shows flash and RAM use |
| **Upload** | Builds and flashes it (about 50 s on the FNK0114S) |
| Console → **Serial** | Serial monitor (115200 baud). It closes during uploads and reopens after |
| **Restore console** | Flashes the retro NES/GB console firmware back (FNK0114S, see below) |
| **Copy to SD** | Copies project files to the SD card. Needs the console firmware running, on its ROM list |

An ESP32 runs one firmware at a time, so uploading an app replaces whatever was on the board.
On the FNK0114S, esp32_dev uses the same partition table as the retro
console firmware (an NES/Game Boy emulator) the board was set up with. An upload leaves the
console's ROM and settings partitions and the SD card alone, and **Restore console** puts
the console back. It runs `retro/retro_bt/build.sh upload` from a `retro` checkout next to
this repo (`../retro`; set `RETRO_BT=/path/to/retro_bt` to use another place). **Copy to SD**
uses `../retro/tools/sdcard.py` (or `E32_SDCARD_SCRIPT`). Without that checkout, everything
else works and these two buttons report an error.

To measure speed on the board, build with the FPS log and watch the serial output:

```sh
node hal/esp32/build_app.mjs --project examples/hello --board boards/fnk0114s.json \
  --build-dir .e32-cache/esp32/hello-fps --define E32_FPS_LOG --upload
```

## Arduino UNO Q

The UNO Q runs Debian Linux on its Qualcomm QRB2210 processor. esp32_dev uses that side: an app
becomes a normal Linux program (the `hal/linux` backend, on SDL2), built **on the board** and
shown full screen on a monitor plugged into the UNO Q through a USB-C hub with video out. The
480x320 screen is scaled up by a whole number and letterboxed, so pixels look the same as in the
emulator. The STM32 microcontroller and the LED matrix aren't used yet.

Once, on the board (from a terminal on its desktop, or `ssh arduino@<board-name>.local`):

```sh
sudo apt install build-essential libsdl2-dev
```

Then pick **Arduino UNO Q** as the board in the IDE and choose the device in **🔌 Device**:

- **USB:** with the UNO Q plugged in, it is listed as `adb:<serial>` (needs `adb`, from Android
  platform-tools; Android phones on adb are left out);
- **network:** start the IDE with `E32_LINUX_HOSTS=arduino@<board-name>.local npm run dev` and it is
  listed as `ssh:arduino@<board-name>.local`. SSH must log in without a password (`ssh-copy-id`, or a
  `Host` entry in `~/.ssh/config`); `E32_SSH_OPTS="-i ~/.ssh/my_key"` passes extra ssh options.

| Button | On the UNO Q |
|---|---|
| **Build for board** | Compiles here with SDL2 (`brew install sdl2`) to check for errors; the board isn't needed |
| **Upload** | Sends the sources to `~/e32/apps/<app>` on the board, builds them there (a few seconds, only changed files), stops the app that was running and starts the new one |
| Console → **Serial** | Follows the app's output (`~/e32/app.log` on the board) |
| **🔌 Device** → Identify | Shows the board model, Debian version, RAM and which app runs; it restarts nothing |

Keys are the same as in the browser (arrows, Z/X/A/S, Q/W, Enter, Shift, Escape = MENU); Ctrl+Q
quits and F11 switches between full screen and a window. Save files go to
`~/.local/share/e32/<app>/`. Without a desktop session, SDL draws through KMS/DRM, which needs the
user in the `video` and `render` groups.

The native build also runs on a Mac or Linux PC, handy for checking speed or input outside the
browser: `node hal/linux/build_app.mjs --project examples/hello --board uno-q --build-dir /tmp/hello`
then `E32_WINDOWED=1 /tmp/hello/out/app`.

## Adding a board

1. Copy `boards/fnk0114s.json` to `boards/<id>.json` and fill it in.
   [`boards/schema.json`](boards/schema.json) documents every field:
   - the display driver and pins, passed to TFT_eSPI as `build_flags`;
   - touch, buttons, audio and SD;
   - `free_heap_bytes`, the emulator's heap budget;
   - `hal.band_height` and `hal.draw_list_bytes`;
   - `arduino_fqbn` and `upload_speed`.
2. Keep `"verified": false` until an app has been flashed and seen running on the real board.
3. `npm run test:contract` validates it. Then build hello for it:
   `node hal/esp32/build_app.mjs --project examples/hello --board boards/<id>.json --build-dir .e32-cache/esp32/hello-<id>`
4. It appears in the IDE's board list, and the emulator takes its resolution from the profile.

## Tests

| Command | What it runs |
|---|---|
| `npm test` | All unit and integration tests: contract, runtime, examples, boards, server, IDE logic, chat (with a stand-in for `claude`), ESP32 builds of the FNK0114S, and the Linux backend (pixels equal to the emulator's, upload through a stand-in for `ssh`; needs SDL2) |
| `E32_TEST_ESP32=1 npm test` | The same, plus a hello build for every board profile with arduino-cli (slow) |
| `npm run test:contract` | `e32.h` compiles with em++ and the ESP32 toolchain, and every board profile validates |
| `npm run test:e2e` | The real server and a headless Chrome on a copy of `examples/`: edit, hot swap, error marks, screen fit, and a real Claude chat round trip (costs a few cents; `-- --no-chat` skips it) |
| `npm run docs:screenshots` | Regenerates the pictures in `docs/img/` from the real IDE (`-- --skip-ide` skips the paid Claude chat) |

## Layout

```
hal/include/e32.h     the app API (the contract)
hal/common/           renderer, drawing API and font shared by every build
hal/wasm/             WebAssembly backend + build_app.mjs (em++)
hal/esp32/            ESP32 backend (TFT_eSPI DMA, XPT2046, Bluepad32, SD, DAC) + build_app.mjs
hal/linux/            Linux backend (SDL2: Arduino UNO Q) + build_app.mjs, ssh/adb transport
boards/               board profiles + schema
runtime/              the browser emulator (createEmulator)
server/               Node server (127.0.0.1): files, builds, flash, serial, SD, chat; API.md
web/                  the IDE (Monaco, emulator panel, console, chat panel)
examples/             sample apps
tools/                screenshot generator
docs/img/             README pictures
tests/                tests
```

The server API and the seams between the parts are in [`server/API.md`](server/API.md).
Progress and known issues are in [`STATUS.md`](STATUS.md).

## Credits and licences

- The Bluetooth pad code in `hal/esp32/src/bt_pad.cpp` comes from the retro console firmware
  (`retro_bt`, based on Anemoia-ESP32, GPLv3), including its GameSir G7 Pro fixes.
- The 5x7 font is Adafruit GFX `glcdfont` (BSD).
- Monaco editor (MIT), `ws` (MIT), Bluepad32 and BTstack (see their licences).
