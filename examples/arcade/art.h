// art.h - Glowmoth's tileset and sprite sheet, drawn as ASCII art and packed to PAL4 at
// compile time (constexpr), so the pixels are plain static const data in flash.
//
// One character per pixel; its position in KEY is the palette index. '.' (index 0) is
// transparent. Each image is a column of 16x16 cells: cell n starts at y = 16 * n.
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "e32.h"

namespace art {

static constexpr int CELL = 16;

// Palette (PAL4): index = position of the character in KEY.
static constexpr char KEY[] = ".kdrlmgcwyoRpPbB";
static const e32_color PALETTE[16] = {
    E32_RGB(0, 0, 0),         // .  transparent
    E32_RGB(12, 8, 20),       // k  outline
    E32_RGB(44, 36, 62),      // d  rock dark
    E32_RGB(74, 62, 98),      // r  rock mid
    E32_RGB(118, 104, 146),   // l  rock light
    E32_RGB(28, 92, 52),      // m  moss dark
    E32_RGB(86, 178, 84),     // g  moss light
    E32_RGB(70, 210, 236),    // c  crystal
    E32_RGB(255, 255, 255),   // w  white
    E32_RGB(255, 222, 70),    // y  yellow
    E32_RGB(255, 140, 30),    // o  orange
    E32_RGB(224, 44, 52),     // R  red
    E32_RGB(110, 56, 150),    // p  bat
    E32_RGB(176, 112, 220),   // P  bat light
    E32_RGB(150, 108, 68),    // b  moth body
    E32_RGB(236, 214, 170),   // B  moth wing
};

template <size_t N>
struct Bytes { uint8_t d[N]; };

constexpr int index_of(char c) {
    for (int i = 0; KEY[i]; i++)
        if (KEY[i] == c) return i;
    return 0;
}

// Pack W x H characters (rows concatenated, no separators) into PAL4 bytes.
template <int W, int H, size_t L>
constexpr Bytes<(W + 1) / 2 * H> pal4(const char (&s)[L]) {
    static_assert(L - 1 == (size_t)W * H, "art size does not match W x H");
    Bytes<(W + 1) / 2 * H> out{};
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++) {
            const int v = index_of(s[y * W + x]);
            uint8_t &b = out.d[y * ((W + 1) / 2) + x / 2];
            b = (uint8_t)(b | ((x & 1) ? v : (v << 4)));
        }
    return out;
}

// ---- tiles ------------------------------------------------------------------------------
enum Tile : uint16_t {
    T_ROCK = 0,     // solid interior
    T_CEIL,         // ceiling edge (rock above, ragged bottom)
    T_FLOOR,        // floor edge with moss
    T_STALACTITE,   // spike hanging from the ceiling
    T_STALAGMITE,   // spike growing from the floor
    T_CRYSTAL,      // interior with a crystal (decor)
    T_CEIL_GLOW,    // ceiling edge with glow worms
    T_FLOOR_SHROOM, // floor edge with a mushroom
    T_COUNT
};

static constexpr char TILE_ART[] =
    // T_ROCK
    "dddrdddddddkdddd"
    "ddddddrddddkdddd"
    "drddddddddkddrdd"
    "dddddddddddddddd"
    "ddddkkddddddddrd"
    "dddddkdddrdddddd"
    "ddrddddddddddddd"
    "dddddddddddkdddd"
    "dddddrdddddkkddd"
    "dkdddddddddddddd"
    "dkkddddddrdddddd"
    "ddddddddddddddrd"
    "ddrdddkddddddddd"
    "ddddddkddddddddd"
    "dddddddddddrdddd"
    "ddddddddrddddddd"
    // T_CEIL
    "dddrdddddddkdddd"
    "ddddddrddddkdddd"
    "drddddddddkddrdd"
    "dddddddddddddddd"
    "ddddkkddddddddrd"
    "dddddkdddrdddddd"
    "ddrddddddddddddd"
    "dddddddddddkdddd"
    "rddddrddddddddrd"
    "rrdddddrrddddrrr"
    "lrrdrrrlrrrdrrlr"
    "llrrlllkllrrlllk"
    "klllkkk.kllllkk."
    ".kkk...k..klk..."
    "...k.......k...."
    "...........k...."
    // T_FLOOR
    "................"
    "...g.......g...."
    "..gmg..g..gmg..."
    ".gmmg.gmg.gmmg.g"
    "gmmmmgmmmgmmmmgm"
    "mmmmmmmmmmmmmmmm"
    "rmrmmrmmrmmrmmrm"
    "rrdrrdrrrdrrdrrr"
    "ddddddrdddddddrd"
    "dddkdddddddddddd"
    "ddddkddddrdddddd"
    "drdddddddddkdddd"
    "ddddddddddddkddd"
    "ddddrddddddddddd"
    "dddddddkdddddrdd"
    "dddddddddddddddd"
    // T_STALACTITE
    "kdddddddddddddk."
    ".kddrdddddrddk.."
    ".kdddddddddddk.."
    "..kddddrddddk..."
    "..kldddddddlk..."
    "...kldddddlk...."
    "...kldrdddlk...."
    "....kldddlk....."
    "....kldddlk....."
    ".....klrlk......"
    ".....kldlk......"
    "......klk......."
    "......klk......."
    ".......k........"
    ".......c........"
    "................"
    // T_STALAGMITE
    "................"
    ".......g........"
    ".......k........"
    "......klk......."
    "......kgk......."
    ".....kldlk......"
    ".....klrlk......"
    "....kldddlk....."
    "....klgddlk....."
    "...kldrdddlk...."
    "...kldddgdlk...."
    "..kldddddddlk..."
    "..kddddrddddk..."
    ".kdddddddddddk.."
    ".kddrdddddrddk.."
    "kdddddddddddddk."
    // T_CRYSTAL
    "dddrdddddddkdddd"
    "ddddddrddddkdddd"
    "drdddddkddkddrdd"
    "ddddddkckddddddd"
    "dddddkcwckddddrd"
    "ddddkccwcckddddd"
    "ddrdkcwcccrddddd"
    "dddkccccwckkdddd"
    "ddddkcccckdkkddd"
    "dkddkkcckddddddd"
    "dkkdddkkddrddddd"
    "ddddddddddddddrd"
    "ddrdddkddddddddd"
    "ddddddkddddddddd"
    "dddddddddddrdddd"
    "ddddddddrddddddd"
    // T_CEIL_GLOW
    "dddrdddddddkdddd"
    "ddddddrddddkdddd"
    "drddddddddkddrdd"
    "dddddddddddddddd"
    "ddddkkddddddddrd"
    "dddddkdddrdddddd"
    "ddrddddddddddddd"
    "dddddddddddkdddd"
    "rddddrddddddddrd"
    "rrdddddrrddddrrr"
    "lrrdrrrlrrrdrrlr"
    "llrrlllkllrrlllk"
    "klclkkk.kllclkk."
    ".k.k...k..k.k..."
    "..c........w...."
    "..c........c...."
    // T_FLOOR_SHROOM
    ".....kkkk......."
    "....kooyok......"
    "...kowoooyk....."
    "...kooooowk....."
    "....kkbbkk......"
    ".....kBBk..g...."
    "..g..kBBk.gmg..."
    ".gmg.kBBkgmmg..g"
    "gmmmgmBBmmmmmmgm"
    "mmmmmmmmmmmmmmmm"
    "rmrmmrmmrmmrmmrm"
    "rrdrrdrrrdrrdrrr"
    "ddddddrdddddddrd"
    "dddkdddddddddddd"
    "ddddkddddrdddddd"
    "drdddddddddkdddd";

static constexpr auto TILE_PIXELS = pal4<CELL, CELL * T_COUNT>(TILE_ART);
static const e32_image TILESET = {CELL, CELL * T_COUNT, E32_FMT_PAL4, 0, TILE_PIXELS.d, PALETTE, 0};

// ---- sprites ----------------------------------------------------------------------------
enum Sprite : int {
    S_MOTH_UP = 0, S_MOTH_DOWN,   // faces right; flip X to face left, flip Y when it tumbles
    S_BAT_UP, S_BAT_DOWN,         // faces left; flip X to face right
    S_SPARK_BIG, S_SPARK_SMALL,
    S_HEART,
    S_SPIDER,                     // hangs from a thread (drawn as a line)
    S_WISP_A, S_WISP_B,           // a cyan ghost light
    S_BEETLE_A, S_BEETLE_B,       // armored charger, faces left
    S_COUNT
};

static constexpr char SPRITE_ART[] =
    // S_MOTH_UP
    "................"
    ".......BBB....k."
    ".....BBBwBB..k.."
    "....BBBBBBBBk..."
    "...BBBwBBBBk...."
    "....BBBBBBk....."
    ".kbbbbbbbbbbk..."
    "kbbbbbbbbbbbwk.."
    ".kbbbbbbbbbbk..."
    "....k...k......."
    "....k...k......."
    ".....kyyk......."
    ".....yyyo......."
    "......yo........"
    "................"
    "................"
    // S_MOTH_DOWN
    "................"
    "..............k."
    ".............k.."
    "............k..."
    "...........k...."
    "..........k....."
    ".kbbbbbbbbbbk..."
    "kbbbbbbbbbbbwk.."
    ".kbbbbbbbbbbk..."
    "...BBBBBBk......"
    "..BBBwBBBBB....."
    "..BBBBBBBBBB...."
    "...BBBBwBBB....."
    "....kyyBBB......"
    ".....yyyo......."
    "......yo........"
    // S_BAT_UP
    "................"
    ".p............p."
    ".pp..........pp."
    ".ppp..kk....ppp."
    ".pPpp.kppk.ppPp."
    ".pPPppppppppPPp."
    "..pPPRpRppppPp.."
    "..ppPwppwpppPpp."
    "...ppkppppkpp..."
    "....p.kppk.p...."
    ".......kk......."
    "................"
    "................"
    "................"
    "................"
    "................"
    // S_BAT_DOWN
    "................"
    "................"
    "................"
    "......kk........"
    ".....kppk......."
    "....pRpRpppp...."
    "..ppwppwpppppp.."
    ".pPPpppppppPPPp."
    ".pPPpkppppkpPPp."
    ".pPp..kppk..pPp."
    ".pp....kk....pp."
    ".p............p."
    "................"
    "................"
    "................"
    "................"
    // S_SPARK_BIG
    "................"
    "................"
    ".......y........"
    ".......y........"
    "......yoy......."
    "...y.yowoy.y...."
    "....yowwwoy....."
    "..yyowwwwwoyy..."
    "....yowwwoy....."
    "...y.yowoy.y...."
    "......yoy......."
    ".......y........"
    ".......y........"
    "................"
    "................"
    "................"
    // S_SPARK_SMALL
    "................"
    "................"
    "................"
    "................"
    ".......o........"
    "......ooo......."
    ".....oyyyo......"
    "....oywwwyo....."
    ".....oyyyo......"
    "......ooo......."
    ".......o........"
    "................"
    "................"
    "................"
    "................"
    "................"
    // S_HEART
    "................"
    "................"
    "..kkk....kkk...."
    ".kRRRk..kRRRk..."
    "kRRwRRkkRRRRRk.."
    "kRwRRRRRRRRRRk.."
    "kRRRRRRRRRRRRk.."
    ".kRRRRRRRRRRk..."
    "..kRRRRRRRRk...."
    "...kRRRRRRk....."
    "....kRRRRk......"
    ".....kRRk......."
    "......kk........"
    "................"
    "................"
    "................"
    // S_SPIDER
    "................"
    ".......kk......."
    "..k...kddk...k.."
    "...k.kddddk.k..."
    "....kdrrrrdk...."
    "kk.kdrRdRrrdk.kk"
    "..kkdrrrrrrdkk.."
    ".k.kdrrrrrrdk.k."
    "k...kdrrrrdk...k"
    "...k.kddddk.k..."
    "..k...kkkk...k.."
    ".k............k."
    "................"
    "................"
    "................"
    "................"
    // S_WISP_A
    "................"
    "................"
    ".....cccc......."
    "....cwwwcc......"
    "...cwwkwwkc....."
    "...cwwwwwwcc...."
    "...ccwwwwwcc...."
    "....cccwccc.c..."
    ".....cccccc.c..."
    "......ccc.cc...."
    ".......cc.c....."
    "........c......."
    "................"
    "................"
    "................"
    "................"
    // S_WISP_B
    "................"
    "................"
    ".....cccc......."
    "....cwwwcc......"
    "...cwwkwwkc....."
    "...cwwwwwwcc...."
    "...ccwwwwwcc...."
    "....cccwccc....."
    "...c.cccccc....."
    "....cc.ccc......"
    ".....c..cc......"
    ".........c......"
    "................"
    "................"
    "................"
    "................"
    // S_BEETLE_A
    "................"
    "................"
    "................"
    "......kkkkk....."
    "....kkRRRRRkk..."
    "..kkRRwRRRRoRk.."
    ".kyRRwRRRRRoRRk."
    "kyykRRRRRRRoRRk."
    ".kkkRRRRRRRoRRk."
    "...kkkkkkkkkkk.."
    "...k..k...k..k.."
    "..k..k...k..k..."
    "................"
    "................"
    "................"
    "................"
    // S_BEETLE_B
    "................"
    "................"
    "................"
    "......kkkkk....."
    "....kkRRRRRkk..."
    "..kkRRwRRRRoRk.."
    ".kyRRwRRRRRoRRk."
    "kyykRRRRRRRoRRk."
    ".kkkRRRRRRRoRRk."
    "...kkkkkkkkkkk.."
    "..k..k...k..k..."
    "...k..k...k..k.."
    "................"
    "................"
    "................"
    "................";

static constexpr auto SPRITE_PIXELS = pal4<CELL, CELL * S_COUNT>(SPRITE_ART);
static const e32_image SPRITES = {CELL, CELL * S_COUNT, E32_FMT_PAL4, 0, SPRITE_PIXELS.d, PALETTE, 0};

inline void draw_sprite(int sprite, int x, int y, uint32_t flags) {
    e32_blit_region(&SPRITES, 0, sprite * CELL, CELL, CELL, x, y, flags);
}

}  // namespace art
