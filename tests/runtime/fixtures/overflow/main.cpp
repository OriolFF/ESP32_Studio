#include "e32.h"
void app_init(void) {}
void app_frame(uint32_t dt) {
    (void)dt;
    e32_clear(E32_BLACK);
    for (int i = 0; i < 4000; i++) e32_fill_rect(i % 480, (i / 480) * 2, 1, 1, E32_WHITE);
}
