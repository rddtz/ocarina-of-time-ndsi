/* Touch panel on the DSi bottom screen: the 3DS port's panel (game/port/src/3ds_main.c, "PORT (2026-09-30): touch
 * panel on the bottom screen"; docs/3ds-touch-panel.md), copied with its layout, look and behaviour.
 *   left:   VIEW (C-up: first person / Navi), rupees, small keys, STICK (touch stick on / off), HUD, OCARINA
 *   centre: hearts + magic, the minimap (software-drawn from gPortMinimap, port_minimap.h),
 *           tabs GEAR / MAP / ITEMS (START straight to that pause page)
 *   right:  C-left (Y), C-down (I), C-right (X) with live item icons + ammo, BOOTS (cycles owned boots)
 * DSi differences:
 * - The 3DS drawing code paints a 320x240 RGB565 off-screen buffer (row-major here). Only the sub engine's banks H+I
 *   (48K) are free (A-D hold textures), so the screen is a 256x192 8-bit bitmap: changed 5x5 source blocks are
 *   downscaled (area filter) to 4x4 and mapped to a fixed palette (6x6x6 cube + 40 greys, ordered dither).
 * - Touches are mapped 256x192 -> 320x240. No settings file (STICK/HUD are not saved), no New 3DS ZL/ZR tags.
 * - The 3DS's SCREEN pad (always 4:3 here) is the STICK switch: while on, a touch on the map is an analog stick.
 * Everything redraws only when it changes, as on the 3DS. */
#include <nds.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "port_minimap.h"

extern const unsigned char* Port_GetItemIcon(int itemId);
extern int gPortInCutscene;     /* z_play.c: a cutscene is running (the panel goes black) */
extern unsigned gPortPlaySerial; /* z_play.c: counts gameplay frames (stale = title screen, file select: black too) */

/* N64 controller button bits (include/controller.h) */
#define BTN_START_  0x1000
#define BTN_CUP_    0x0008
#define BTN_CDOWN_  0x0004
#define BTN_CLEFT_  0x0002
#define BTN_CRIGHT_ 0x0001

int dsi_panel_on;
static int sTouchUi, sTouchUiRedraw;
static u16 sFb[320 * 240];   /* the panel as the 3DS draws it (RGB565, row-major) */
static u16 sPrev[320 * 240]; /* what the screen shows (per 5x5 block: only changed blocks are converted) */
static int sDx0 = 320, sDy0 = 240, sDx1, sDy1; /* dirty rectangle since the last present */

static void Dirty(int x, int y, int w, int h) {
    if (x < sDx0) sDx0 = x < 0 ? 0 : x;
    if (y < sDy0) sDy0 = y < 0 ? 0 : y;
    if (x + w > sDx1) sDx1 = x + w > 320 ? 320 : x + w;
    if (y + h > sDy1) sDy1 = y + h > 240 ? 240 : y + h;
}

#define PRGB(r, g, b) (u16)((((r) >> 3) << 11) | (((g) >> 2) << 5) | ((b) >> 3))
#define COL_TEXT   PRGB(244, 244, 244)
#define COL_SHADOW PRGB(20, 20, 24)
#define COL_DIM    PRGB(196, 198, 206) /* "not available": still readable on the stone plates (130 was not, v42) */

/* item ids used by the panel (include/item.h) */
#define PANEL_ITEM_OCARINA_FAIRY   0x07
#define PANEL_ITEM_OCARINA_OF_TIME 0x08
#define PANEL_ITEM_BOOTS_KOKIRI    0x44

enum { P_VIEW, P_STICK, P_HUD, P_OCARINA, P_CLEFT, P_CDOWN, P_CRIGHT, P_BOOTS, P_GEAR, P_MAP, P_ITEMS, P_COUNT };
typedef struct {
    s16 x, y, w, h;
    const char* label;
    u16 btn;  /* N64 bits while held; 0 = tap action */
    s8 page;  /* pause page for the tabs (PAUSE_ITEM 0, MAP 1, EQUIP 3), -1 otherwise */
    u8 tr, tg, tb; /* tab face colour (0,0,0 = stone) */
} PanelPad;
static const PanelPad sPads[P_COUNT] = {
    { 4, 4, 56, 52, "VIEW", BTN_CUP_, -1, 0, 0, 0 },
    { 4, 112, 56, 34, "STICK", 0, -1, 0, 0, 0 },
    { 4, 148, 56, 32, "HUD", 0, -1, 0, 0, 0 },
    { 4, 184, 56, 52, "OCARINA", 0, -1, 0, 0, 0 },
    { 260, 4, 56, 56, "Y", BTN_CLEFT_, -1, 0, 0, 0 },
    { 260, 64, 56, 56, "I", BTN_CDOWN_, -1, 0, 0, 0 }, /* touch item slot I */
    { 260, 124, 56, 56, "X", BTN_CRIGHT_, -1, 0, 0, 0 },
    { 260, 184, 56, 52, "BOOTS", 0, -1, 0, 0, 0 },
    { 66, 208, 60, 30, "GEAR", BTN_START_, 3, 52, 116, 60 },
    { 130, 208, 60, 30, "MAP", BTN_START_, 1, 140, 44, 48 },
    { 194, 208, 60, 30, "ITEMS", BTN_START_, 0, 48, 72, 150 },
};
/* centre column */
#define MAP_X 66
#define MAP_Y 34
#define MAP_W 188
#define MAP_H 170

static inline void Px(int x, int y, u16 c) {
    if ((unsigned)x < 320 && (unsigned)y < 240) sFb[y * 320 + x] = c;
}
static inline u16 PxGet(int x, int y) {
    return ((unsigned)x < 320 && (unsigned)y < 240) ? sFb[y * 320 + x] : 0;
}
static inline int Noise(int x, int y) { /* stable per-pixel grain for the stone look, -8..7 */
    unsigned h = (unsigned)(x * 374761393 + y * 668265263);
    h = (h ^ (h >> 13)) * 1274126177u;
    return (int)((h >> 24) & 15) - 8;
}
static inline int RoundDiv(int a, int b) { /* a / b to the nearest integer, b > 0 */
    return a >= 0 ? (a + b / 2) / b : -((-a + b / 2) / b);
}
static inline int Clamp8(int v) {
    return v < 0 ? 0 : (v > 255 ? 255 : v);
}
static void FillRect(int x, int y, int w, int h, u16 c) {
    int i, j;
    for (j = y; j < y + h; j++) {
        for (i = x; i < x + w; i++) Px(i, j, c);
    }
}
/* textured fill: base colour + grain */
static void FillStone(int x, int y, int w, int h, int r, int g, int b, int grain) {
    int i, j;
    u16 shade[16]; /* by grain: Noise has 16 values */
    for (i = 0; i < 16; i++) {
        int n = (i - 8) * grain / 8;
        shade[i] = PRGB(Clamp8(r + n), Clamp8(g + n), Clamp8(b + n));
    }
    for (j = y; j < y + h; j++) {
        for (i = x; i < x + w; i++) Px(i, j, shade[Noise(i, j) + 8]);
    }
}
static u16 Blend565(u16 bg, int r, int g, int b, int a) { /* a 0..255 */
    int br = (bg >> 11) << 3, bgc = ((bg >> 5) & 63) << 2, bb = (bg & 31) << 3;
    return PRGB(br + (r - br) * a / 255, bgc + (g - bgc) * a / 255, bb + (b - bb) * a / 255);
}
/* bevelled stone button: light stone rim, face inside */
static void DrawPlate(const PanelPad* p, int pressed) {
    int x = p->x, y = p->y, w = p->w, h = p->h;
    int rim = pressed ? 150 : 196;
    int tab = p->tr | p->tg | p->tb;
    FillStone(x, y, w, h, rim, rim - 6, rim - 16, 10);
    FillRect(x, y, w, 1, PRGB(236, 232, 220));
    FillRect(x, y + h - 1, w, 1, PRGB(70, 66, 60));
    FillRect(x + w - 1, y, 1, h, PRGB(96, 92, 84));
    if (tab) {
        FillStone(x + 4, y + 4, w - 8, h - 4, pressed ? p->tr / 2 : p->tr, pressed ? p->tg / 2 : p->tg,
                  pressed ? p->tb / 2 : p->tb, 6);
    } else {
        int f = pressed ? 96 : 150;
        FillStone(x + 3, y + 3, w - 6, h - 6, f, f - 4, f - 12, 12);
    }
    Px(x, y, 0), Px(x + w - 1, y, 0), Px(x, y + h - 1, 0), Px(x + w - 1, y + h - 1, 0);
}
/* the libnds console font: 1 bpp, 8 bytes per glyph, bit 0 = leftmost column (libctru's is bit 7) */
#define FONT_BIT(col) (1u << (col))
static const u8* FontGlyph(unsigned ch) {
    const ConsoleFont* f = &consoleGetDefault()->font;
    if (ch < f->asciiOffset || ch >= (unsigned)f->asciiOffset + f->numChars) return NULL;
    return (const u8*)f->gfx + (ch - f->asciiOffset) * 8;
}
/* 8x8 text with the console font, transparent, 1-pixel drop shadow; scale 1 or 2 */
static void DrawTextS(int x, int y, const char* s, u16 c, int scale) {
    int pass;
    for (pass = 0; pass < 2; pass++) {
        const char* t = s;
        int cx = x + (pass == 0 ? 1 : 0), cy = y + (pass == 0 ? 1 : 0);
        u16 col = pass == 0 ? COL_SHADOW : c;
        for (; *t; t++, cx += 8 * scale) {
            const u8* g = FontGlyph((unsigned char)*t);
            int r, bit;
            if (g == NULL) continue;
            for (r = 0; r < 8 * scale; r++) {
                for (bit = 0; bit < 8 * scale; bit++) {
                    if (g[r / scale] & FONT_BIT(bit / scale)) Px(cx + bit, cy + r, col);
                }
            }
        }
    }
}
static void DrawText(int x, int y, const char* s, u16 c) {
    DrawTextS(x, y, s, c, 1);
}
/* the columns a console-font glyph actually draws (first, last; -1 for a blank) */
static void GlyphInk(unsigned char ch, int* first, int* last) {
    const u8* g = FontGlyph(ch);
    int r, col, bits = 0;
    *first = *last = -1;
    if (g == NULL) return;
    for (r = 0; r < 8; r++) bits |= g[r];
    for (col = 0; col < 8; col++) {
        if (bits & FONT_BIT(col)) {
            if (*first < 0) *first = col;
            *last = col;
        }
    }
}
/* centered on the pixels drawn, not on 8-pixel cells; a label wider than a 56-pixel pad's inside closes up to 7
 * pixels per letter (the console font leaves one column blank) */
static void DrawTextCB(int cx, int y, const char* s, u16 c, int bold) {
    int n = (int)strlen(s), adv = n * 8 > 48 ? 7 : 8, i, lo = 1 << 20, hi = -1, f, l;
    char one[2] = { 0, 0 };
    for (i = 0; i < n; i++) {
        GlyphInk((unsigned char)s[i], &f, &l);
        if (f >= 0) {
            lo = i * adv + f < lo ? i * adv + f : lo;
            hi = i * adv + l > hi ? i * adv + l : hi;
        }
    }
    if (hi < 0) return;
    hi += bold; /* bold: drawn twice, one pixel apart */
    for (i = 0; i < n; i++) {
        one[0] = s[i];
        DrawText(cx - (hi - lo + 1) / 2 - lo + i * adv, y, one, c);
        if (bold) DrawText(cx - (hi - lo + 1) / 2 - lo + i * adv + 1, y, one, c);
    }
}
static void DrawTextC(int cx, int y, const char* s, u16 c) {
    DrawTextCB(cx, y, s, c, 0);
}
/* 32x32 RGBA32 item icon at size px (nearest), alpha-blended; dim = disabled button */
static void DrawIcon(int x, int y, const u8* rgba, int size, int dim) {
    int i, j, x0 = 32, x1 = -1, y0 = 32, y1 = -1;
    if (rgba == NULL) return;
    /* centered on the pixels the art covers, not on its 32x32 cell: item art sits up to 2 texels off-center */
    for (j = 0; j < 32; j++) {
        for (i = 0; i < 32; i++) {
            if (rgba[(((j * 32 + i) * 4) + 3) ^ 7] != 0) {
                x0 = i < x0 ? i : x0, x1 = i > x1 ? i : x1;
                y0 = j < y0 ? j : y0, y1 = j > y1 ? j : y1;
            }
        }
    }
    if (x1 < 0) return;
    x += RoundDiv((32 - (x0 + x1 + 1)) * size, 64);
    y += RoundDiv((32 - (y0 + y1 + 1)) * size, 64);
    for (j = 0; j < size; j++) {
        for (i = 0; i < size; i++) {
            /* game RAM keeps logical byte k at address k ^ 7 (u64-swapped, as on the 3DS) */
            int o = ((j * 32 / size) * 32 + (i * 32 / size)) * 4;
            int r = rgba[o ^ 7], g = rgba[(o + 1) ^ 7], b = rgba[(o + 2) ^ 7], a = rgba[(o + 3) ^ 7];
            if (a == 0) continue;
            if (dim) r = g = b = (r + g + b) / 6;
            Px(x + i, y + j, Blend565(PxGet(x + i, y + j), r, g, b, a));
        }
    }
}

/* ---- panel state (what is on screen) ---- */
static int sHeldPad = -1;
static int sStickOn; /* the STICK switch */
static PortHudInfo sShown;
static int sShownIconsOk = -1, sShownNavi, sShownHud = -1;
static int sNaviPulse; /* the NAVI pad's phase while Navi calls (1: green) */
static const u8* sShownIconSeg;
static unsigned sLastHudSerial, sLastMapSerial;
static int sHudStale = 99, sMapStale = 99;
static unsigned sLastPlaySerial, sPlayStale = 99;
static int sMapRedrawPending; /* draw the map again at the next chance (after a cutscene) */

static int IconsOk(void) {
    return sHudStale < 4 && gPortHudIconSeg != NULL;
}

/* the texels of the C pads' icons, to redraw them only when they changed (the three pads take 25 ms) */
static u32 sShownIconSum;
static u32 IconSum(void) {
    u32 h = 2166136261u;
    int i;
    if (IconsOk()) {
        const u32* t = (const u32*)(const void*)(gPortHudIconSeg + 32 * 32 * 4); /* C-left, C-down, C-right */
        for (i = 0; i < 3 * 32 * 32; i++) h = (h ^ t[i]) * 16777619u;
    }
    return h;
}

static void DrawPad(int i) {
    const PanelPad* p = &sPads[i];
    int cx = p->x + p->w / 2;
    char buf[8];
    DrawPlate(p, i == sHeldPad);
    if (i >= P_CLEFT && i <= P_CRIGHT) {
        int c = i - P_CLEFT;
        if (sShown.cItem[c] < 0x56 && IconsOk()) {
            DrawIcon(cx - 22, p->y + 5, gPortHudIconSeg + (c + 1) * 32 * 32 * 4, 44, sShown.cDisabled[c]);
            if (sShown.cAmmo[c] >= 0) {
                snprintf(buf, sizeof(buf), "%d", sShown.cAmmo[c]);
                DrawText(p->x + p->w - 5 - 8 * (int)strlen(buf), p->y + p->h - 13, buf,
                         sShown.cAmmo[c] == 0 ? PRGB(255, 90, 60) : PRGB(120, 250, 120));
            }
        }
        DrawText(p->x + 4, p->y + 4, p->label, PRGB(255, 230, 120));
    } else if (i == P_BOOTS) {
        if (sShown.boots >= 1 && sShown.boots <= 3) {
            DrawIcon(cx - 20, p->y + 3, Port_GetItemIcon(PANEL_ITEM_BOOTS_KOKIRI + sShown.boots - 1), 40, 0);
        }
        DrawTextC(cx, p->y + p->h - 12, "BOOTS", COL_TEXT);
    } else if (i == P_OCARINA) {
        int have = sShown.ocarina == PANEL_ITEM_OCARINA_FAIRY || sShown.ocarina == PANEL_ITEM_OCARINA_OF_TIME;
        if (have) DrawIcon(cx - 20, p->y + 3, Port_GetItemIcon(sShown.ocarina), 40, 0);
        DrawTextC(cx, p->y + p->h - 12, "OCARINA", have ? COL_TEXT : COL_DIM);
    } else if (i == P_VIEW && sShownNavi) {
        /* Navi wants to talk (the VIEW eye gives way to her): a glowing fairy, "NAVI", pulsing blue / green */
        int fy = p->y + 20, dx, dy, green = sNaviPulse;
        int gr = green ? 120 : 120, gg = green ? 255 : 200, gb = green ? 150 : 255;
        if (green) {
            FillRect(p->x + 2, p->y + 2, p->w - 4, 2, PRGB(140, 255, 150));
            FillRect(p->x + 2, p->y + p->h - 4, p->w - 4, 2, PRGB(140, 255, 150));
            FillRect(p->x + 2, p->y + 2, 2, p->h - 4, PRGB(140, 255, 150));
            FillRect(p->x + p->w - 4, p->y + 2, 2, p->h - 4, PRGB(140, 255, 150));
        }
        for (dy = -16; dy <= 16; dy++) {
            for (dx = -24; dx <= 24; dx++) {
                int d2 = dx * dx + dy * dy;
                /* wings: two tilted ellipses on each side */
                int wx = dx < 0 ? -dx : dx, wyU = dy + 5, wyD = dy - 7;
                if ((wx > 5 && (wx - 13) * (wx - 13) * 9 + wyU * wyU * 49 <= 9 * 49 * 4) ||
                    (wx > 5 && (wx - 11) * (wx - 11) * 16 + wyD * wyD * 64 <= 16 * 64 * 2)) {
                    Px(cx + dx, fy + dy, Blend565(PxGet(cx + dx, fy + dy), 200, 235, 255, 150));
                }
                if (d2 <= 144) { /* glow */
                    int a = 255 - d2 * 255 / 144;
                    Px(cx + dx, fy + dy, Blend565(PxGet(cx + dx, fy + dy), gr, gg, gb, a));
                }
                if (d2 <= 16) Px(cx + dx, fy + dy, PRGB(250, 255, 255));
            }
        }
        DrawTextC(cx, p->y + p->h - 13, "NAVI", green ? PRGB(160, 255, 160) : PRGB(150, 220, 255));
    } else if (i == P_VIEW) {
        /* an eye: the VIEW button */
        int ey = p->y + 21, dx, dy;
        for (dy = -9; dy <= 9; dy++) {
            for (dx = -18; dx <= 18; dx++) {
                if (dx * dx * 81 + dy * dy * 324 <= 81 * 324) Px(cx + dx, ey + dy, PRGB(240, 240, 248));
                if (dx * dx + dy * dy <= 49) Px(cx + dx, ey + dy, PRGB(100, 80, 200));
                if (dx * dx + dy * dy <= 9) Px(cx + dx, ey + dy, PRGB(16, 16, 32));
            }
        }
        DrawTextC(cx, p->y + p->h - 13, "VIEW", COL_TEXT);
    } else if (i == P_STICK) {
        DrawTextC(cx, p->y + 6, "STICK", COL_TEXT); /* the touch stick (StickTouch) */
        DrawTextC(cx, p->y + 19, sStickOn ? "ON" : "OFF", PRGB(255, 230, 120));
    } else if (i == P_HUD) {
        DrawTextC(cx, p->y + 5, "HUD", COL_TEXT); /* the HUD on the top screen */
        DrawTextC(cx, p->y + 18, gPortHudTop ? "ON" : "OFF", PRGB(255, 230, 120));
    } else {
        /* tab: bold label, centered on its pixels between the tab's side rims */
        DrawTextCB(cx, p->y + 12, p->label, COL_TEXT, 1);
    }
    Dirty(p->x, p->y, p->w, p->h);
}

static void DrawHeart(int x, int y, int fill16) { /* 9x8 heart, fill in 16ths (quarters shown) */
    static const char* const sShape[8] = { ".XX.XX..", "XXXXXXX.", "XXXXXXX.", "XXXXXXX.",
                                           ".XXXXX..", "..XXX...", "...X....", "........" };
    int r, c;
    for (r = 0; r < 7; r++) {
        for (c = 0; c < 7; c++) {
            if (sShape[r][c] != 'X') continue;
            /* quarters: fill from the bottom-left quadrant clockwise, approximated by columns */
            int filled = fill16 >= 16 || (fill16 > 0 && c < (fill16 * 7 + 15) / 16);
            Px(x + c, y + r, filled ? PRGB(230, 30, 40) : PRGB(70, 40, 44));
        }
    }
}

static void DrawStatus(void) {
    int i, hearts;
    FillStone(MAP_X, 0, MAP_W, MAP_Y - 2, 26, 22, 20, 4);
    if (sShown.valid) {
        hearts = sShown.healthCapacity / 16;
        for (i = 0; i < hearts && i < 20; i++) {
            int fill = sShown.health - i * 16;
            DrawHeart(MAP_X + 6 + (i % 10) * 10, 4 + (i / 10) * 9, fill < 0 ? 0 : (fill > 16 ? 16 : fill));
        }
        if (sShown.magicCapacity > 0) {
            int w = sShown.magicCapacity * (MAP_W - 12) / 96; /* 48 = single, 96 = double magic */
            int f = sShown.magic * (MAP_W - 12) / 96;
            FillRect(MAP_X + 5, 24, w + 2, 6, PRGB(230, 230, 230));
            FillRect(MAP_X + 6, 25, w, 4, PRGB(20, 20, 20));
            FillRect(MAP_X + 6, 25, f, 4, PRGB(40, 200, 60));
        }
    }
    Dirty(MAP_X, 0, MAP_W, MAP_Y - 2);
}

/* the pixels a console-font string draws: columns x0..x1 (8 per character) and rows y0..y1 */
static void TextInk(const char* s, int* x0, int* x1, int* y0, int* y1) {
    int i, r, f, l;
    *x0 = *y0 = 1 << 20, *x1 = *y1 = -1;
    for (i = 0; s[i]; i++) {
        const u8* g = FontGlyph((unsigned char)s[i]);
        GlyphInk((unsigned char)s[i], &f, &l);
        if (f < 0) continue;
        *x0 = i * 8 + f < *x0 ? i * 8 + f : *x0;
        *x1 = i * 8 + l > *x1 ? i * 8 + l : *x1;
        for (r = 0; r < 8; r++) {
            if (g[r]) {
                *y0 = r < *y0 ? r : *y0;
                *y1 = r > *y1 ? r : *y1;
            }
        }
    }
}

/* rupees and small keys: icon + number centered in the left column (its pads' centre, x 32) */
char gDsiFpsText[12]; /* dsi_gfx.c, with fps=1 in settings.txt */
static char sShownFps[12];
static void DrawCounters(void) {
    char buf[16];
    int x0, x1, y0, y1, left;
    FillStone(0, 60, 64, 52, 40, 42, 46, 6);
    if (sShown.rupees >= 0) {
        int dy;
        snprintf(buf, sizeof(buf), "%d", sShown.rupees);
        TextInk(buf, &x0, &x1, &y0, &y1);
        left = 32 - (10 + 4 + (x1 - x0 + 1)) / 2; /* the rupee is 10 pixels wide, then a 4-pixel gap */
        for (dy = 0; dy < 14; dy++) {            /* green rupee, rows 66..79 */
            int half = dy < 4 ? dy + 2 : (dy < 10 ? 5 : 14 - dy + 1);
            FillRect(left + 5 - half, 66 + dy, half * 2, 1, dy < 7 ? PRGB(90, 230, 110) : PRGB(40, 170, 60));
        }
        DrawTextS(left + 14 - x0, 66 + (14 - (y1 - y0 + 1)) / 2 - y0, buf, PRGB(150, 250, 150), 1);
    }
    if (sShown.keys >= 0) {
        snprintf(buf, sizeof(buf), "%d", sShown.keys);
        TextInk(buf, &x0, &x1, &y0, &y1);
        left = 32 - (8 + 4 + (x1 - x0 + 1)) / 2; /* small key: 8 pixels wide, rows 88..103 */
        FillRect(left, 88, 7, 7, PRGB(210, 210, 220));
        FillRect(left + 2, 90, 3, 3, PRGB(40, 42, 46));
        FillRect(left + 2, 95, 3, 9, PRGB(210, 210, 220));
        FillRect(left + 5, 99, 3, 2, PRGB(210, 210, 220));
        FillRect(left + 5, 102, 3, 2, PRGB(210, 210, 220));
        DrawText(left + 12 - x0, 88 + (16 - (y1 - y0 + 1)) / 2 - y0, buf, COL_TEXT);
    }
    strcpy(sShownFps, gDsiFpsText);
    DrawText(4, 104, sShownFps, COL_TEXT);
    Dirty(0, 60, 64, 52);
}

/* ---- minimap ---- */
/* the rectangles the markers cover: what a redraw restores from the map's base and shows */
typedef struct { s16 x, y, w, h; } MapBox;
#define MAP_BOXES (2 + PORT_MINIMAP_MAX_MARKS + 3 + 1) /* icons, marks, arrows; never full */
static MapBox sMapBox[MAP_BOXES];
static int sMapBoxes;
static void MapMark(int x, int y, int w, int h) {
    int x1 = x + w, y1 = y + h;
    if (x < MAP_X) x = MAP_X;
    if (y < MAP_Y) y = MAP_Y;
    if (x1 > MAP_X + MAP_W) x1 = MAP_X + MAP_W;
    if (y1 > MAP_Y + MAP_H) y1 = MAP_Y + MAP_H;
    if (x1 <= x || y1 <= y || sMapBoxes >= MAP_BOXES) return;
    sMapBox[sMapBoxes++] = (MapBox){ (s16)x, (s16)y, (s16)(x1 - x), (s16)(y1 - y) };
}

static void MapTri(float cx, float cy, short yaw, float size, u16 col) {
    /* arrow along yaw: world +x is right and +z is down on the map */
    float a = yaw * (3.14159265f / 32768.0f);
    float fx = sinf(a), fy = cosf(a);
    float px[3] = { cx + fx * size, cx - fx * size * 0.6f + fy * size * 0.6f, cx - fx * size * 0.6f - fy * size * 0.6f };
    float py[3] = { cy + fy * size, cy - fy * size * 0.6f - fx * size * 0.6f, cy - fy * size * 0.6f + fx * size * 0.6f };
    int x0 = (int)floorf(fminf(px[0], fminf(px[1], px[2]))), x1 = (int)ceilf(fmaxf(px[0], fmaxf(px[1], px[2])));
    int y0 = (int)floorf(fminf(py[0], fminf(py[1], py[2]))), y1 = (int)ceilf(fmaxf(py[0], fmaxf(py[1], py[2])));
    int x, y, k, dx[3], dy[3], row[3];
    MapMark(x0 - 1, y0 - 1, x1 - x0 + 3, y1 - y0 + 3);
    for (k = 0; k < 3; k++) { /* edge functions at the pixel centres, vertices in 1/1024 pixels: 20 pixels squared fit */
        int n = (k + 1) % 3, ax = (int)(px[k] * 1024.0f), ay = (int)(py[k] * 1024.0f);
        dx[k] = (int)(px[n] * 1024.0f) - ax, dy[k] = (int)(py[n] * 1024.0f) - ay;
        row[k] = dx[k] * ((y0 - 1) * 1024 + 512 - ay) - dy[k] * ((x0 - 1) * 1024 + 512 - ax);
    }
    for (y = y0 - 1; y <= y1 + 1; y++) {
        int e0 = row[0], e1 = row[1], e2 = row[2];
        for (x = x0 - 1; x <= x1 + 1; x++) {
            if (((e0 >= 0 && e1 >= 0 && e2 >= 0) || (e0 < 0 && e1 < 0 && e2 < 0)) && x >= MAP_X && x < MAP_X + MAP_W &&
                y >= MAP_Y && y < MAP_Y + MAP_H) {
                Px(x, y, col);
            }
            e0 -= dy[0] * 1024, e1 -= dy[1] * 1024, e2 -= dy[2] * 1024;
        }
        for (k = 0; k < 3; k++) row[k] += dx[k] * 1024;
    }
}

static int MapTexel(const PortMinimap* m, int tx, int ty, int* lum) { /* alpha 0..255 */
    const u8* t = m->tex;
    int idx = ty * m->w + tx;
    int nib = (t[(idx >> 1) ^ 7] >> ((idx & 1) ? 0 : 4)) & 0xF; /* byte k at k ^ 7 */
    if (m->fmt == PORT_MINIMAP_I4) {
        *lum = 255;
        return nib * 17;
    }
    *lum = (nib >> 1) * 255 / 7;
    return (nib & 1) ? 255 : 0;
}

static void DrawMapInto(int have);
static void DrawParchment(void);
static void DsiPresent(void);

/* dungeon floors: a column of floor buttons left of the map, as on the pause map page; tapping a floor shows that
 * floor's map, tapping it again - or the map - goes back to the room map. Data: gPortFloorMap (z_map_exp.c). */
#define FLOOR_BTN_W 24
#define FLOOR_BTN_H 16
#define FLOOR_INSET 34 /* map pixels on the left taken by the buttons */
static int sMapInset;       /* FLOOR_INSET in a dungeon, else 0 */
static int sFloorView = -1; /* the floor slot shown, -1 = the room map */
static int sFloorStale = 99;
static unsigned sLastFloorSerial;
/* the floor list stays while the game is paused (Map_Update, which refreshes the list, and the minimap export stop) */
static int FloorsPaused(void) {
    return sFloorStale >= 4 && sHudStale < 4 && sMapStale >= 4;
}
static int FloorCount(void) {
    return (sFloorStale < 4 || FloorsPaused()) ? gPortFloorMap.numFloors : 0;
}
static int FloorBtnY(int k, int n) {
    return MAP_Y + (MAP_H - n * (FLOOR_BTN_H + 3) + 3) / 2 + k * (FLOOR_BTN_H + 3);
}
static void FloorLabel(int id, char lab[4]) {
    if (id >= 1 && id <= 8) {
        snprintf(lab, 4, "%dF", 9 - id);
    } else {
        snprintf(lab, 4, "B%d", id - 8);
    }
}
static void DrawFloorButtons(void) {
    const PortFloorMap* f = &gPortFloorMap;
    int n = FloorCount(), k;
    for (k = 0; k < n; k++) {
        int x = MAP_X + 5, y = FloorBtnY(k, n), sel = f->slot[k] == sFloorView, id = f->label[k];
        char lab[4];
        FloorLabel(id, lab);
        FillRect(x, y, FLOOR_BTN_W, FLOOR_BTN_H, PRGB(64, 46, 30));
        if (sel) {
            FillStone(x + 1, y + 1, FLOOR_BTN_W - 2, FLOOR_BTN_H - 2, 60, 96, 200, 6);
        } else {
            FillStone(x + 1, y + 1, FLOOR_BTN_W - 2, FLOOR_BTN_H - 2, 150, 146, 138, 10);
        }
        DrawTextC(x + FLOOR_BTN_W / 2, y + 4, lab, COL_TEXT);
        if (f->slot[k] == f->curSlot) { /* Link's floor: a yellow arrow pointing at it */
            int r;
            for (r = 0; r < 4; r++) FillRect(x + FLOOR_BTN_W + 1 + r, y + 4 + r, 1, 8 - 2 * r, PRGB(250, 210, 30));
        }
    }
}
/* the floor's map: 96x85 (two 48x85 CI4 halves, the second ALIGN16(2040) = 2048 bytes on), fitted right of the
 * buttons, with its floor as a title and a "BACK TO ROOM" bar under it */
#define FLOOR_TITLE_H 18
#define FLOOR_BACK_H 20
static void DrawFloorView(void) {
    const PortFloorMap* f = &gPortFloorMap;
    float s, ox, oy;
    int x, y, k, cx = MAP_X + sMapInset + (MAP_W - sMapInset) / 2;
    int bx = MAP_X + sMapInset + 8, bw = MAP_W - sMapInset - 16, by = MAP_Y + MAP_H - FLOOR_BACK_H - 8;
    char lab[4] = "", title[16];
    DrawParchment();
    for (k = 0; k < f->numFloors; k++) {
        if (f->slot[k] == sFloorView) FloorLabel(f->label[k], lab);
    }
    snprintf(title, sizeof(title), "%s MAP", lab);
    DrawTextCB(cx, MAP_Y + 9, title, PRGB(70, 44, 20), 1);
    FillRect(bx, by, bw, FLOOR_BACK_H, PRGB(64, 46, 30));
    FillStone(bx + 1, by + 1, bw - 2, FLOOR_BACK_H - 2, 60, 96, 200, 6);
    DrawTextC(cx, by + 6, "BACK TO ROOM", COL_TEXT);
    if (f->tex == NULL || f->mapSlot != sFloorView) return; /* loading (the next update) */
    s = fminf((MAP_W - sMapInset - 8) / 96.0f, (MAP_H - FLOOR_TITLE_H - FLOOR_BACK_H - 20) / 85.0f);
    ox = MAP_X + sMapInset + (MAP_W - sMapInset - 96 * s) * 0.5f;
    oy = MAP_Y + 4 + FLOOR_TITLE_H + (MAP_H - FLOOR_TITLE_H - FLOOR_BACK_H - 20 - 85 * s) * 0.5f;
    for (y = MAP_Y + 2; y < MAP_Y + MAP_H - 2; y++) {
        int ty = (int)floorf((y + 0.5f - oy) / s);
        if (ty < 0 || ty >= 85) continue;
        for (x = MAP_X + sMapInset; x < MAP_X + MAP_W - 2; x++) {
            int tx = (int)floorf((x + 0.5f - ox) / s), idx, b, nib;
            u16 c;
            if (tx < 0 || tx >= 96) continue;
            idx = ty * 48 + tx % 48;
            b = f->tex[((tx / 48) * 2048 + (idx >> 1)) ^ 7]; /* game memory: byte k at k ^ 7 */
            nib = (idx & 1) ? (b & 15) : (b >> 4);
            c = f->pal[nib];
            if (nib == f->curRoomIndex) {
                Px(x, y, PRGB(110, 210, 255)); /* Link's room (the pause page makes it pulse) */
            } else if (c & 1) {
                Px(x, y, PRGB(((c >> 11) & 31) * 255 / 31, ((c >> 6) & 31) * 255 / 31, ((c >> 1) & 31) * 255 / 31));
            }
        }
    }
}
static u32 FloorSig(void) {
    const PortFloorMap* f = &gPortFloorMap;
    u32 sig = (u32)FloorCount() * 31u + (u32)(f->curSlot + 1) * 37u + (u32)(sFloorView + 1) * 41u + (u32)sMapInset;
    int k;
    for (k = 0; k < FloorCount(); k++) sig = sig * 33u + f->slot[k] * 7u + f->label[k];
    if (sFloorView >= 0) {
        sig = sig * 33u + (u32)(f->mapSlot + 1) * 43u + (u32)(f->curRoomIndex + 1) * 47u + (u32)(uintptr_t)f->tex;
        for (k = 0; k < 16; k++) sig = sig * 33u + f->pal[k];
    }
    return sig;
}

/* the parchment and the resampled map texture only change with the room: cached (map rectangle only), keyed by what
 * they depend on; a redraw copies them and paints only the markers */
static u16 sMapBase[MAP_W * MAP_H];
static u32 sMapBaseKey;
static int sMapBaseValid;
static float sMapBaseS, sMapBaseOx, sMapBaseOy;

static void MapCopyToBase(void) {
    int y;
    for (y = 0; y < MAP_H; y++) memcpy(&sMapBase[y * MAP_W], &sFb[(MAP_Y + y) * 320 + MAP_X], MAP_W * sizeof(u16));
}
static void MapCopyFromBase(void) {
    int y;
    for (y = 0; y < MAP_H; y++) memcpy(&sFb[(MAP_Y + y) * 320 + MAP_X], &sMapBase[y * MAP_W], MAP_W * sizeof(u16));
}

static void DrawMapBase(int have, float* ps, float* pox, float* poy);

static void DrawRoomMapInto(int have);
static void DrawMapInto(int have) {
    if (sFloorView >= 0) {
        DrawFloorView();
    } else {
        DrawRoomMapInto(have);
    }
    DrawFloorButtons();
}

static u32 MapKey(int have) { /* what the base depends on */
    const PortMinimap* m = &gPortMinimap;
    u32 key = (u32)have * 0x9E3779B1u ^ (u32)(uintptr_t)m->tex * 31u ^ (u32)m->w * 7u ^ (u32)m->h * 13u ^
              (u32)m->r * 29u ^ (u32)m->g * 37u ^ (u32)m->b * 41u ^ (u32)sMapInset * 0x01000193u;
    if (have && m->tex != NULL && m->w > 0 && m->h > 0) { /* same buffer, new room: sample the texels */
        const u8* t = m->tex;
        int n = m->w * m->h / 2, k;
        for (k = 0; k < 64; k++) key = key * 33u + t[(k * (n / 64)) ^ 7];
    }
    return key;
}
static void DrawMarkers(int have);

static void DrawRoomMapInto(int have) {
    u32 key = MapKey(have);
    if (!sMapBaseValid || key != sMapBaseKey) {
        DrawMapBase(have, &sMapBaseS, &sMapBaseOx, &sMapBaseOy);
        MapCopyToBase();
        sMapBaseKey = key;
        sMapBaseValid = 1;
    } else {
        MapCopyFromBase();
    }
    DrawMarkers(have);
}

static void DrawMarkers(int have) {
    const PortMinimap* m = &gPortMinimap;
    float s, ox, oy;
    int x;
    sMapBoxes = 0;
    if (!have || m->w <= 0 || m->h <= 0) return;
    s = sMapBaseS, ox = sMapBaseOx, oy = sMapBaseOy;
#define MX(v) (ox + ((v) - m->x) * s)
#define MY(v) (oy + ((v) - m->y) * s)
    for (x = 0; x < m->numIcons; x++) {
        int ix = (int)MX(m->iconX[x]), iy = (int)MY(m->iconY[x]);
        MapMark(ix, iy, 8, 8);
        FillRect(ix, iy, 8, 8, PRGB(60, 30, 20));
        FillRect(ix + 1, iy + 1, 6, 6, PRGB(220, 70, 40));
    }
    for (x = 0; x < m->numMarks; x++) {
        int mx = (int)MX(m->markX[x]), my = (int)MY(m->markY[x]);
        MapMark(mx, my, 9, 9);
        if (m->markType[x] == 0 /* MAP_MARK_CHEST */) {
            FillRect(mx, my, 9, 7, PRGB(70, 36, 16));
            FillRect(mx + 1, my + 1, 7, 5, PRGB(210, 60, 40));
            FillRect(mx + 1, my + 3, 7, 1, PRGB(240, 200, 60));
        } else { /* boss */
            FillRect(mx, my, 9, 9, PRGB(30, 20, 20));
            FillRect(mx + 1, my + 1, 7, 7, PRGB(240, 240, 240));
            FillRect(mx + 2, my + 3, 2, 2, PRGB(200, 20, 20));
            FillRect(mx + 5, my + 3, 2, 2, PRGB(200, 20, 20));
        }
    }
    if (m->compass) {
        MapTri(MX(m->startX), MY(m->startY), m->startYaw, 7, PRGB(200, 0, 0));
        MapTri(MX(m->playerX), MY(m->playerY), m->playerYaw, 9, PRGB(40, 40, 20));
        MapTri(MX(m->playerX), MY(m->playerY), m->playerYaw, 7, PRGB(250, 240, 0));
    }
#undef MX
#undef MY
}

/* The 3DS drew the map into a shadow copy (its framebuffer is scanned out); here sFb is off-screen already and only
 * the changed blocks reach the screen (DsiPresent), so the map is drawn in place. While only the markers move, just
 * the rectangles under them are restored, drawn and compared (the whole map: 25 ms every other update of a walk). */
static int sMapDrawn; /* sFb shows the room map: its base, the markers of sMapBox and the floor buttons of sMapDrawnSig */
static u32 sMapDrawnSig;
static void DrawMap(int have) {
    u32 fsig = FloorSig();
    if (sMapDrawn && sMapBaseValid && sFloorView < 0 && fsig == sMapDrawnSig && MapKey(have) == sMapBaseKey) {
        MapBox old[MAP_BOXES];
        int i, y, n = sMapBoxes, buttons = 0;
        DsiPresent(); /* the pads drawn so far: the dirty rectangle is used for each box below */
        memcpy(old, sMapBox, n * sizeof(old[0]));
        for (i = 0; i < n; i++) {
            const MapBox* b = &old[i];
            for (y = b->y; y < b->y + b->h; y++) {
                memcpy(&sFb[y * 320 + b->x], &sMapBase[(y - MAP_Y) * MAP_W + b->x - MAP_X], b->w * sizeof(u16));
            }
            buttons |= b->x < MAP_X + sMapInset;
        }
        DrawMarkers(have);
        for (i = 0; i < sMapBoxes; i++) buttons |= sMapBox[i].x < MAP_X + sMapInset;
        if (buttons) DrawFloorButtons();
        for (i = 0; i < n; i++) Dirty(old[i].x, old[i].y, old[i].w, old[i].h), DsiPresent();
        for (i = 0; i < sMapBoxes; i++) Dirty(sMapBox[i].x, sMapBox[i].y, sMapBox[i].w, sMapBox[i].h), DsiPresent();
        return;
    }
    DrawMapInto(have);
    sMapDrawn = sFloorView < 0;
    sMapDrawnSig = fsig;
    Dirty(MAP_X, MAP_Y, MAP_W, MAP_H);
}

/* the parchment and the map texture, fitted to the frame (its scale/offset returned for the markers) */
static void DrawMapBase(int have, float* ps, float* pox, float* poy) {
    const PortMinimap* m = &gPortMinimap;
    float s, ox, oy, inv;
    int x, y, bx0, by0, bx1, by1, lum;
    *ps = 1.0f, *pox = 0.0f, *poy = 0.0f;
    DrawParchment();
    if (!have || m->w <= 0 || m->h <= 0) return;
    /* fit the drawn part of the texture (plus the markers) to the frame: N64 maps sit in a corner of
     * their texture; shown large and centred (right of the floor buttons in a dungeon) */
    bx0 = m->w, by0 = m->h, bx1 = -1, by1 = -1;
    if (m->tex != NULL) {
        for (y = 0; y < m->h; y++) {
            for (x = 0; x < m->w; x++) {
                if (MapTexel(m, x, y, &lum) != 0) {
                    if (x < bx0) bx0 = x;
                    if (x > bx1) bx1 = x;
                    if (y < by0) by0 = y;
                    if (y > by1) by1 = y;
                }
            }
        }
    }
    if (bx1 < 0) bx0 = 0, by0 = 0, bx1 = m->w - 1, by1 = m->h - 1; /* nothing drawn: whole frame */
    bx1++, by1++;
    s = fminf((MAP_W - sMapInset - 16) / (float)(bx1 - bx0), (MAP_H - 16) / (float)(by1 - by0));
    if (s > 3.0f) s = 3.0f;
    ox = MAP_X + sMapInset + (MAP_W - sMapInset - (bx1 - bx0) * s) * 0.5f - bx0 * s;
    oy = MAP_Y + (MAP_H - (by1 - by0) * s) * 0.5f - by0 * s;
    inv = 1.0f / s;
    if (m->tex != NULL) {
        /* the game's colours are for a dark screen: darken them onto the parchment */
        int r = m->r * 2 / 5, g = m->g * 2 / 5, b = m->b * 2 / 5 + 70;
        s16 col[MAP_W]; /* the texel column of each pixel column, -1: none */
        for (x = MAP_X + sMapInset + 2; x < MAP_X + MAP_W - 2; x++) {
            int tx = (int)floorf((x + 0.5f - ox) * inv);
            col[x - MAP_X] = (s16)(tx < bx0 || tx >= bx1 ? -1 : tx);
        }
        for (y = MAP_Y + 2; y < MAP_Y + MAP_H - 2; y++) {
            int ty = (int)floorf((y + 0.5f - oy) * inv), tx0 = -1, a = 0, cr = 0, cg = 0, cb = 0;
            u16* d = &sFb[y * 320];
            if (ty < by0 || ty >= by1) continue;
            for (x = MAP_X + sMapInset + 2; x < MAP_X + MAP_W - 2; x++) {
                int tx = col[x - MAP_X];
                if (tx < 0) continue;
                if (tx != tx0) { /* neighbours share a texel (up to 3x) */
                    tx0 = tx;
                    a = MapTexel(m, tx, ty, &lum);
                    if (a != 0) cr = r * lum / 255, cg = g * lum / 255, cb = b * lum / 255;
                }
                if (a != 0) d[x] = Blend565(d[x], cr, cg, cb, a);
            }
        }
    }
    *ps = s, *pox = ox, *poy = oy;
}

/* parchment with a darker burnt edge */
static void DrawParchment(void) {
    int x, y;
    for (y = MAP_Y; y < MAP_Y + MAP_H; y++) {
        u16* row = &sFb[y * 320];
        int ey = y - MAP_Y < MAP_Y + MAP_H - 1 - y ? y - MAP_Y : MAP_Y + MAP_H - 1 - y, n = 0;
        u16 inner = 0;
        for (x = MAP_X; x < MAP_X + MAP_W; x++) {
            int e = x - MAP_X, d;
            if (x == MAP_X || !(x & 1)) { /* the grain is per 2x2 pixels */
                n = Noise(x >> 1, y >> 1) * 2;
                inner = PRGB(Clamp8(206 + n), Clamp8(176 + n), Clamp8(116 + n));
            }
            if (MAP_X + MAP_W - 1 - x < e) e = MAP_X + MAP_W - 1 - x;
            if (ey < e) e = ey;
            if (e >= 10) {
                row[x] = inner;
                continue;
            }
            d = (10 - e) * 7;
            row[x] = PRGB(Clamp8(206 - d + n), Clamp8(176 - d * 5 / 4 + n), Clamp8(116 - d * 3 / 2 + n));
        }
    }
    Dirty(MAP_X, MAP_Y, MAP_W, MAP_H);
}

/* ---- DSi screen: 320x240 RGB565 -> 256x192 8-bit bitmap (sub engine BG3, banks H + I) ---- */
#define PAL_GREY 216 /* 0..215: 6x6x6 cube (levels k * 51), 216..255: 40 greys (k * 255 / 39) */
#define GREY_CHROMA 24 /* max - min at or below this: drawn from the grey ramp */
static u8 sQ51[16][256], sQ39[16][256]; /* ordered-dither quantizers per Bayer threshold */
static const u8 kBayer[4][4] = { { 0, 8, 2, 10 }, { 12, 4, 14, 6 }, { 3, 11, 1, 9 }, { 15, 7, 13, 5 } };

static void DsiScreenInit(void) {
    int i, v;
    for (i = 0; i < 216; i++) {
        BG_PALETTE_SUB[i] = RGB15((i / 36) * 51 >> 3, ((i / 6) % 6) * 51 >> 3, (i % 6) * 51 >> 3);
    }
    for (i = 0; i < 40; i++) {
        int g = (i * 255 / 39) >> 3;
        BG_PALETTE_SUB[PAL_GREY + i] = RGB15(g, g, g);
    }
    for (i = 0; i < 16; i++) {
        for (v = 0; v < 256; v++) {
            int q = (v + (2 * i + 1) * 51 / 32) / 51;
            sQ51[i][v] = (u8)(q > 5 ? 5 : q);
            q = (v * 39 + (2 * i + 1) * 255 / 32) / 255;
            sQ39[i][v] = (u8)(q > 39 ? 39 : q);
        }
    }
    videoSetModeSub(MODE_5_2D);
    vramSetBankH(VRAM_H_SUB_BG);
    vramSetBankI(VRAM_I_SUB_BG_0x06208000);
    bgInitSub(3, BgType_Bmp8, BgSize_B8_256x256, 0, 0);
    memset((void*)BG_GFX_SUB, 0, 256 * 192); /* black, as sPrev (all 0) says */
    memset(sPrev, 0, sizeof(sPrev));
}

/* one 5x5 source block -> 4x4 screen pixels: area filter (each screen pixel covers 1.25 x 1.25 source pixels) */
static void DownBlock(int bx, int by) {
    const u16* s = sFb + by * 5 * 320 + bx * 5;
    int R[5][5], G[5][5], B[5][5], hr[5][4], hg[5][4], hb[5][4], i, j;
    vu16* dst = (vu16*)BG_GFX_SUB + (by * 4 * 256 + bx * 4) / 2;
    for (j = 0; j < 5; j++) {
        for (i = 0; i < 5; i++) {
            unsigned c = s[j * 320 + i], r = c >> 11, g = (c >> 5) & 63, b = c & 31;
            R[j][i] = (int)((r << 3) | (r >> 2)), G[j][i] = (int)((g << 2) | (g >> 4)), B[j][i] = (int)((b << 3) | (b >> 2));
        }
        for (i = 0; i < 4; i++) {
            hr[j][i] = R[j][i] * (4 - i) + R[j][i + 1] * (1 + i);
            hg[j][i] = G[j][i] * (4 - i) + G[j][i + 1] * (1 + i);
            hb[j][i] = B[j][i] * (4 - i) + B[j][i + 1] * (1 + i);
        }
    }
    for (j = 0; j < 4; j++) {
        u8 idx[4];
        for (i = 0; i < 4; i++) {
            /* / 25 as * 1311 >> 15 */
            int r = ((hr[j][i] * (4 - j) + hr[j + 1][i] * (1 + j)) * 1311 + 16384) >> 15;
            int g = ((hg[j][i] * (4 - j) + hg[j + 1][i] * (1 + j)) * 1311 + 16384) >> 15;
            int b = ((hb[j][i] * (4 - j) + hb[j + 1][i] * (1 + j)) * 1311 + 16384) >> 15;
            int mx = r > g ? (r > b ? r : b) : (g > b ? g : b), mn = r < g ? (r < b ? r : b) : (g < b ? g : b);
            int m = kBayer[j][i];
            if (r > 255) r = 255;
            if (g > 255) g = 255;
            if (b > 255) b = 255;
            if (mx - mn <= GREY_CHROMA) {
                idx[i] = (u8)(PAL_GREY + sQ39[m][(r * 85 + g * 86 + b * 85) >> 8]);
            } else {
                idx[i] = (u8)(sQ51[m][r] * 36 + sQ51[m][g] * 6 + sQ51[m][b]);
            }
        }
        dst[j * 128] = (u16)(idx[0] | (idx[1] << 8));
        dst[j * 128 + 1] = (u16)(idx[2] | (idx[3] << 8));
    }
}

/* the dirty rectangle's 5x5 blocks that differ from the screen are converted */
static void DsiPresent(void) {
    int bx0, bx1, by0, by1, bx, by, j;
    if (sDx1 <= sDx0 || sDy1 <= sDy0) return;
    bx0 = sDx0 / 5, bx1 = (sDx1 + 4) / 5, by0 = sDy0 / 5, by1 = (sDy1 + 4) / 5;
    sDx0 = 320, sDy0 = 240, sDx1 = sDy1 = 0;
    for (by = by0; by < by1; by++) {
        for (bx = bx0; bx < bx1; bx++) {
            int o = by * 5 * 320 + bx * 5, diff = 0;
            for (j = 0; j < 5 && !diff; j++) diff = memcmp(&sFb[o + j * 320], &sPrev[o + j * 320], 10);
            if (!diff) continue;
            for (j = 0; j < 5; j++) memcpy(&sPrev[o + j * 320], &sFb[o + j * 320], 10);
            DownBlock(bx, by);
        }
    }
}

/* ---- input ---- */
static int sDiscard(void* cookie, const char* buf, size_t n) {
    (void)cookie;
    (void)buf;
    return (int)n;
}

/* boot finished: the bottom screen becomes the control panel (the console's text stops: stdout/stderr discarded) */
void dsi_panel_init(void) {
    extern void dsi_stderr_init(void* f);
    FILE* sink = funopen(NULL, NULL, sDiscard, NULL, NULL);
    if (sink != NULL) {
        stdout = sink;
        stderr = sink;
        dsi_stderr_init(sink);
    }
    dsi_panel_on = 1;
    DsiScreenInit();
    sTouchUi = 1;
    sTouchUiRedraw = 1;
}

/* Taps between updates: input is read once per update; a quick tap could start and end between two reads and be
 * lost. dsi_pace calls this at each retrace it waits for; a touch that starts there is kept, with where it landed,
 * until the next update's poll (as Port3ds_ScanBetweenUpdates on the 3DS). */
static int sTapDownAcc;        /* a touch started since the last update's poll */
static touchPosition sTapPos;  /* where that touch landed */
static int sScanTouch;         /* touched at the last scan or poll */
void dsi_panel_scan(void) {
    touchPosition t;
    int now;
    if (!sTouchUi) return;
    now = touchRead(&t);
    if (now && !sScanTouch && !sTapDownAcc) {
        sTapPos = t;
        sTapDownAcc = 1;
    }
    sScanTouch = now;
}

/* The touch stick: a touch that starts on the map (STICK on) is a stick centred where it landed, wherever it goes until
 * it is lifted. Nothing is drawn for it. Distances in panel pixels (5/4 of the screen's). */
#define STICK_DEAD 4
#define STICK_FULL 40
static int sStickHeld, sStickX0, sStickY0;
static signed char sStickX, sStickY; /* as the N64 pad reports it: the game takes 7 off each axis */
static void StickTouch(int x, int y) {
    int dx = x - sStickX0, dy = sStickY0 - y; /* up is positive */
    float d = sqrtf((float)(dx * dx + dy * dy)), m = (d - STICK_DEAD) * (60.0f / (STICK_FULL - STICK_DEAD));
    sStickX = sStickY = 0;
    if (m <= 0.0f) return;
    if (m > 60.0f) m = 60.0f;
    dx = (int)(dx * m / d), dy = (int)(dy * m / d);
    sStickX = (signed char)(dx > 0 ? dx + 7 : (dx < 0 ? dx - 7 : 0));
    sStickY = (signed char)(dy > 0 ? dy + 7 : (dy < 0 ? dy - 7 : 0));
}
/* the stick as of the last poll; 0 when it is not touched or centred (the D-pad counts then) */
int dsi_panel_stick(signed char* x, signed char* y) {
    if (!sStickHeld || !(sStickX | sStickY)) return 0;
    *x = sStickX, *y = sStickY;
    return 1;
}

/* held pads -> N64 bits; tap actions; redraws what changed. Called once per update after scanKeys. */
unsigned short dsi_panel_poll(void) {
    static unsigned sPolls;
    int hit = -1, i, iconsOk, floorTap = -2, mapForce = sMapRedrawPending, inCs = 0;
    int held, down;
    touchPosition tp = { 0 };
    PortHudInfo now;
    if (!sTouchUi) return 0;
    sPolls++;
    if (gPortTouchOcarina > 0) gPortTouchOcarina--; /* requests expire if the player could not act */
    if (gPortTouchBoots > 0) gPortTouchBoots--;

    /* the touch this update: held now, or a tap that started since the last poll (maybe already over) */
    held = (keysHeld() & KEY_TOUCH) != 0;
    down = (keysDown() & KEY_TOUCH) != 0 || sTapDownAcc;
    if (sTapDownAcc) {
        tp = sTapPos;
    } else if (held) {
        touchRead(&tp);
    }
    sTapDownAcc = 0;
    sScanTouch = held;
    tp.px = (u16)(tp.px * 5 / 4), tp.py = (u16)(tp.py * 5 / 4); /* 256x192 -> the panel's 320x240 */

    /* freshness of the game-side data */
    sHudStale = (gPortHudSerial != sLastHudSerial) ? 0 : sHudStale + 1;
    sLastHudSerial = gPortHudSerial;
    sMapStale = (gPortMinimap.serial != sLastMapSerial) ? 0 : sMapStale + 1;
    sLastMapSerial = gPortMinimap.serial;
    sFloorStale = (gPortFloorMap.serial != sLastFloorSerial) ? 0 : sFloorStale + 1;
    sLastFloorSerial = gPortFloorMap.serial;
    sPlayStale = (gPortPlaySerial != sLastPlaySerial) ? 0 : sPlayStale + 1;
    sLastPlaySerial = gPortPlaySerial;

    Port_GetHudInfo(&now);
    if (sHudStale >= 4) now.keys = -1; /* the HUD is not being drawn (title, file select) */

    { /* black during cutscenes (z_play.c gPortInCutscene, fresh while the game draws its HUD) and outside gameplay
       * (title screen, file select: gPortPlaySerial not counting), no touch; drawn again afterwards */
        static int sShownCs;
        int cs = (gPortInCutscene && sHudStale < 4) || sPlayStale >= 4;
        if (cs != sShownCs) {
            sShownCs = cs;
            if (cs) {
                FillRect(0, 0, 320, 240, 0);
                sMapDrawn = 0;
                Dirty(0, 0, 320, 240);
                DsiPresent();
            } else {
                sTouchUiRedraw = 1;
                sMapBaseValid = 0;
                sMapRedrawPending = 1;
            }
        }
        if (cs) {
            sHeldPad = -1;
            sStickHeld = 0;
            inCs = 1;
            return 0;
        }
    }

    if (sTouchUiRedraw) {
        sTouchUiRedraw = 0;
        FillStone(0, 0, 320, 240, 40, 42, 46, 6);
        sMapDrawn = 0;
        FillStone(MAP_X - 2, 0, MAP_W + 4, 240, 26, 22, 20, 4);
        Dirty(0, 0, 320, 240);
        sShown = now;
        sShownIconsOk = IconsOk();
        sShownIconSeg = gPortHudIconSeg;
        sShownIconSum = IconSum();
        for (i = 0; i < P_COUNT; i++) DrawPad(i);
        DrawStatus();
        DrawCounters();
        DrawMap(0);
    }

    if (held || down) {
        if (down) { /* a dungeon floor button, or the map to leave a floor's map */
            int k, n = FloorCount();
            for (k = 0; k < n; k++) {
                int bx = MAP_X + 5, by = FloorBtnY(k, n);
                if (tp.px >= bx && tp.px < bx + FLOOR_BTN_W && tp.py >= by && tp.py < by + FLOOR_BTN_H) {
                    floorTap = gPortFloorMap.slot[k] == sFloorView ? -1 : gPortFloorMap.slot[k];
                }
            }
            if (floorTap == -2 && sFloorView >= 0 && tp.px >= MAP_X + sMapInset && tp.px < MAP_X + MAP_W &&
                tp.py >= MAP_Y && tp.py < MAP_Y + MAP_H) {
                floorTap = -1;
            }
        }
        for (i = 0; i < P_COUNT; i++) {
            const PanelPad* p = &sPads[i];
            if (tp.px >= p->x && tp.px < p->x + p->w && tp.py >= p->y && tp.py < p->y + p->h) hit = i;
        }
    }
    if (down) { /* on the map, but not a tap for the floors */
        sStickHeld = sStickOn && floorTap == -2 && tp.px >= MAP_X && tp.px < MAP_X + MAP_W && tp.py >= MAP_Y &&
                     tp.py < MAP_Y + MAP_H;
        sStickX0 = tp.px, sStickY0 = tp.py;
    }
    if (!held) sStickHeld = 0;
    if (sStickHeld) {
        StickTouch(tp.px, tp.py);
        hit = -1; /* sliding over the pads does not press them */
    }
    if (down) {
        if (hit == P_STICK) {
            sStickOn = !sStickOn; /* drawn below, as the pad is pressed */
        } else if (hit == P_HUD) {
            gPortHudTop = !gPortHudTop;
        } else if (hit == P_OCARINA) {
            gPortTouchOcarina = 3;
        } else if (hit == P_BOOTS) {
            gPortTouchBoots = 3;
        } else if (hit >= 0 && sPads[hit].page >= 0) {
            gPortTouchPage = sPads[hit].page;
        }
    }
    { /* dungeon floors: the view follows the taps; leaving the dungeon goes back to the room map */
        int inset = FloorCount() > 0 ? FLOOR_INSET : 0;
        if (FloorCount() == 0 && (sFloorStale < 4 || sFloorStale > 30)) floorTap = -1; /* left the dungeon (or the game) */
        if (floorTap != -2 && floorTap != sFloorView) {
            sFloorView = floorTap;
            gPortFloorReq = floorTap;
            mapForce = 1;
        }
        if (inset != sMapInset) sMapInset = inset, mapForce = 1;
    }
    if (hit != sHeldPad) {
        int old = sHeldPad;
        sHeldPad = hit;
        if (old >= 0) DrawPad(old);
        if (hit >= 0) DrawPad(hit);
    }

    iconsOk = IconsOk();
    /* C pads: item/ammo/disabled changes, and a few refreshes a second while icons may still be
     * arriving by async DMA after an equip */
    if (memcmp(now.cItem, sShown.cItem, 3) || memcmp(now.cDisabled, sShown.cDisabled, 3) ||
        memcmp(now.cAmmo, sShown.cAmmo, sizeof(now.cAmmo)) || iconsOk != sShownIconsOk ||
        (iconsOk && (sShownIconSeg != gPortHudIconSeg || ((sPolls % 20) == 0 && IconSum() != sShownIconSum)))) {
        memcpy(sShown.cItem, now.cItem, 3);
        memcpy(sShown.cDisabled, now.cDisabled, 3);
        memcpy(sShown.cAmmo, now.cAmmo, sizeof(now.cAmmo));
        sShownIconsOk = iconsOk;
        sShownIconSeg = gPortHudIconSeg;
        sShownIconSum = IconSum();
        for (i = 0; i < 3; i++) DrawPad(P_CLEFT + i);
    }
    if (now.boots != sShown.boots) sShown.boots = now.boots, DrawPad(P_BOOTS);
    if (now.ocarina != sShown.ocarina) sShown.ocarina = now.ocarina, DrawPad(P_OCARINA);
    if (gPortHudTop != sShownHud) sShownHud = gPortHudTop, DrawPad(P_HUD);
    {
        int navi = gPortHudNavi && sHudStale < 4;
        static int sNaviPulseT;
        if (navi != sShownNavi) {
            sShownNavi = navi;
            sNaviPulse = 1, sNaviPulseT = 0;
            DrawPad(P_VIEW);
        } else if (navi && ++sNaviPulseT >= 8) { /* ~0.4 s per phase at 20 updates/s */
            sNaviPulseT = 0;
            sNaviPulse ^= 1;
            DrawPad(P_VIEW);
        }
    }
    if (now.rupees != sShown.rupees || now.keys != sShown.keys || strcmp(gDsiFpsText, sShownFps)) {
        sShown.rupees = now.rupees, sShown.keys = now.keys;
        DrawCounters();
    }
    if (now.valid != sShown.valid || now.health != sShown.health || now.healthCapacity != sShown.healthCapacity ||
        now.magic != sShown.magic || now.magicCapacity != sShown.magicCapacity) {
        sShown.valid = now.valid, sShown.health = now.health, sShown.healthCapacity = now.healthCapacity;
        sShown.magic = now.magic, sShown.magicCapacity = now.magicCapacity;
        DrawStatus();
    }

    { /* minimap: redrawn every other poll while the game feeds it, cleared once when it stops */
        static int sMapShown;
        static u32 sMapSig;
        if (sMapStale == 0 && (sPolls & 1)) {
            /* redraw only when something visible changed (arrows move by whole panel pixels) */
            const PortMinimap* m = &gPortMinimap;
            u32 sig = (u32)(uintptr_t)m->tex * 31u + (u32)m->w * 7u + (u32)m->h * 13u + m->compass * 17u +
                      (u32)(int)(m->playerX * 2.0f) * 101u + (u32)(int)(m->playerY * 2.0f) * 1009u +
                      (u32)(m->playerYaw >> 11) * 10007u + (u32)(int)m->startX * 3u + (u32)(int)m->startY * 5u +
                      m->numMarks * 19u + m->numIcons * 23u + (u32)m->r * 29u + (u32)m->g * 37u;
            if (m->tex != NULL && m->w > 0 && m->h > 0) { /* same buffer, new room: sample the texels */
                const u8* t = m->tex;
                int n = m->w * m->h / 2, k;
                for (k = 0; k < 64; k++) sig = sig * 33u + t[(k * (n / 64)) ^ 7];
            }
            sig = sig * 33u + FloorSig();
            if (sFloorView < 0 && (!sMapShown || sig != sMapSig || mapForce)) {
                DrawMap(1);
                sMapSig = sig;
            }
            sMapShown = 1;
        } else if (sMapStale > 6 && sMapShown && sFloorView < 0) {
            DrawMap(0);
            sMapShown = 0;
        } else if (sFloorView < 0 && mapForce) {
            DrawMap(sMapShown);
        }
        if (sFloorView >= 0) { /* a floor's map: redrawn when it or the floor list changes */
            static u32 sFloorSigShown;
            u32 fsig = FloorSig();
            if (fsig != sFloorSigShown || mapForce) {
                DrawMap(1);
                sFloorSigShown = fsig;
            }
            sMapSig = 0; /* the room map is drawn again on the way back */
        }
    }

    sMapRedrawPending = 0;
    DsiPresent();
    /* the tabs press START only when opening a page from gameplay (or closing the pause menu) */
    return (hit >= 0 && !inCs) ? sPads[hit].btn : 0;
}
