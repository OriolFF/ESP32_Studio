// esp32_dev app firmware (generated sketch). hal/esp32/build_app.mjs copies this template to
// <build-dir>/sketch/sketch.ino, the app's sources to src/app/ and the HAL to src/e32/.
// The app implements app_init / app_frame (e32.h); the HAL owns setup and loop.
#include "src/e32/e32_internal.h"

void setup() { e32_esp32_setup(); }

void loop() { e32_esp32_loop(); }
