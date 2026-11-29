// Starfall: catch the falling stars with your basket. Miss three and the game is over.
// The README's "Build your first game" walks through this file step by step.
//
// Controls: LEFT / RIGHT (arrows) or drag a finger; A (Z key) or a tap starts a new game.
#include "e32.h"
#include <stdio.h>   // snprintf (the C standard library works on both builds)

// ---- 1. Art: an 8x8 star, 4 bits per pixel (2 pixels per byte), index 0 = transparent ----
static const uint8_t STAR_PIXELS[] = {
    0x00, 0x01, 0x10, 0x00,
    0x00, 0x01, 0x10, 0x00,
    0x00, 0x12, 0x21, 0x00,
    0x11, 0x12, 0x21, 0x11,
    0x01, 0x11, 0x11, 0x10,
    0x00, 0x11, 0x11, 0x00,
    0x01, 0x10, 0x01, 0x10,
    0x11, 0x00, 0x00, 0x11,
};
static const e32_color STAR_PALETTE[16] = { E32_BLACK, E32_YELLOW, E32_WHITE };
static const e32_image STAR = { 8, 8, E32_FMT_PAL4, 0, STAR_PIXELS, STAR_PALETTE, 0 };

// ---- 2. Game state: plain static variables, no malloc ----------------------------------
static const int MAX_STARS = 12;
struct Star { float x, y, speed; bool alive; };
static Star stars[MAX_STARS];

static const int BASKET_W = 48, BASKET_H = 10;
static float basket_x;                 // left edge
static int score, best, lives;
static bool playing;
static float spawn_timer;

static void new_game(void) {
    for (Star &s : stars) s.alive = false;
    basket_x = (e32_screen_w() - BASKET_W) / 2.0f;
    score = 0;
    lives = 3;
    spawn_timer = 0;
    playing = true;
}

void app_init(void) {
    // ---- 3. Saved data: the best score lives on the SD card (IndexedDB in the browser) --
    if (e32_file_read("best.bin", &best, sizeof best) != (int32_t)sizeof best) best = 0;
    playing = false;
    basket_x = (e32_screen_w() - BASKET_W) / 2.0f;
}

void app_frame(uint32_t dt_ms) {
    const float dt = dt_ms / 1000.0f;             // seconds since the last frame
    const int W = e32_screen_w(), H = e32_screen_h();
    const int basket_y = H - BASKET_H - 6;

    // ---- 4. Input: buttons and touch ----------------------------------------------------
    uint32_t held = e32_buttons();
    int tx, ty;
    bool touching = e32_touch(&tx, &ty);
    if (!playing) {
        if ((e32_buttons_pressed() & (E32_BTN_A | E32_BTN_START)) || touching) new_game();
    } else {
        if (held & E32_BTN_LEFT)  basket_x -= 260 * dt;
        if (held & E32_BTN_RIGHT) basket_x += 260 * dt;
        if (touching) basket_x = tx - BASKET_W / 2.0f;
        if (basket_x < 0) basket_x = 0;
        if (basket_x > W - BASKET_W) basket_x = W - BASKET_W;
    }

    // ---- 5. Update: spawn, fall, catch, miss --------------------------------------------
    if (playing) {
        spawn_timer -= dt;
        if (spawn_timer <= 0) {
            spawn_timer = 0.9f - (score > 40 ? 0.6f : score * 0.015f);   // faster as you score
            for (Star &s : stars) {
                if (s.alive) continue;
                s = { (float)(e32_random() % (W - 8)), -8.0f, 60.0f + e32_random() % 60 + score * 2.0f, true };
                break;
            }
        }
        for (Star &s : stars) {
            if (!s.alive) continue;
            s.y += s.speed * dt;
            bool over_basket = s.x + 8 > basket_x && s.x < basket_x + BASKET_W;
            if (s.y + 8 >= basket_y && s.y < basket_y + BASKET_H && over_basket) {
                s.alive = false;
                score++;
                e32_tone(880 + (score % 8) * 110, 40);                      // a short blip
            } else if (s.y > H) {
                s.alive = false;
                e32_tone(110, 150);
                if (--lives == 0) {
                    playing = false;
                    if (score > best) { best = score; e32_file_write("best.bin", &best, sizeof best); }
                }
            }
        }
    }

    // ---- 6. Draw: every frame starts from scratch ---------------------------------------
    e32_clear(E32_RGB(10, 12, 40));
    for (const Star &s : stars)
        if (s.alive) e32_blit(&STAR, (int)s.x, (int)s.y, E32_FLIP_NONE);
    e32_fill_rect((int)basket_x, basket_y, BASKET_W, BASKET_H, E32_RGB(200, 120, 40));
    e32_fill_rect((int)basket_x + 3, basket_y + 3, BASKET_W - 6, 2, E32_RGB(120, 60, 20));

    char line[40];
    snprintf(line, sizeof line, "Score %d  Best %d", score, best);
    e32_draw_text(6, 6, line, E32_WHITE, E32_NO_BG, 2);
    for (int i = 0; i < lives; i++) e32_fill_circle(W - 14 - i * 16, 13, 5, E32_RED);

    if (!playing) {
        const char *msg = score ? "GAME OVER" : "STARFALL";
        e32_draw_text((W - e32_text_width(msg, 4)) / 2, H / 2 - 30, msg, E32_YELLOW, E32_NO_BG, 4);
        const char *hint = "Press A or tap to play";
        e32_draw_text((W - e32_text_width(hint, 2)) / 2, H / 2 + 14, hint, E32_WHITE, E32_NO_BG, 2);
    }
}
