#!/usr/bin/env bash
# Restores the retro console firmware (NES/GB emulator) on the board after an E32 app was
# flashed: runs the console's own build script in upload mode. Read-only use of the retro repo:
# build.sh only writes its build output to retro_bt/build/ (git-ignored there).
#   hal/esp32/restore_console.sh [--port] [port]   (or PORT=/dev/cu.usbserial-XXXX)
# Port default: the first /dev/cu.usbserial-*. Upload speed comes from build.sh (460800).
set -euo pipefail
# Default: a retro/ checkout next to this repo (../retro/retro_bt).
RETRO_BT="${RETRO_BT:-$(cd "$(dirname "$0")/../../.." && pwd)/retro/retro_bt}"
[ "${1:-}" = "--port" ] && shift   # the server calls it as --port <p> (server/API.md)
PORT="${1:-${PORT:-$(ls /dev/cu.usbserial-* 2>/dev/null | head -1)}}"
if [ -z "$PORT" ]; then
  echo "restore_console: no /dev/cu.usbserial-* port found (is the board plugged in?)" >&2
  exit 2
fi
if [ ! -x "$RETRO_BT/build.sh" ]; then
  echo "restore_console: $RETRO_BT/build.sh not found" >&2
  exit 2
fi
echo "restore_console: flashing the console firmware from $RETRO_BT to $PORT" >&2
PORT="$PORT" exec "$RETRO_BT/build.sh" upload
