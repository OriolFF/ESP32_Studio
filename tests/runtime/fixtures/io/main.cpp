#include "e32.h"
#include <string.h>
#include <stdio.h>
void app_init(void) {
    char buf[32] = {0};
    int32_t r = e32_file_read("save.bin", buf, sizeof buf - 1);
    e32_log("init read=%d '%s' has_storage=%d target=%d", (int)r, r > 0 ? buf : "", e32_has(E32_CAP_STORAGE), e32_target());
    e32_log("bad name write=%d", (int)e32_file_write("../x", "a", 1));
    printf("stdout works %d\n", 42);
}
void app_frame(uint32_t dt) {
    uint32_t p = e32_buttons_pressed(), b = e32_buttons();
    int x = -1, y = -1;
    bool t = e32_touch(&x, &y);
    if (p || t) e32_log("frame dt=%u held=%u pressed=%u touch=%d %d,%d ax=%d", (unsigned)dt, (unsigned)b, (unsigned)p, t, x, y, e32_axis(E32_AXIS_LX));
    if (p & E32_BTN_A) {
        const char *s = "hello file";
        e32_log("write=%d size=%d", (int)e32_file_write("save.bin", s, (uint32_t)strlen(s)), (int)e32_file_size("save.bin"));
    }
    if (p & E32_BTN_START) __builtin_trap();
    e32_clear(E32_BLACK);
}
