/* Graphics on a linear framebuffer.
 *
 * The boot loader (GRUB, through its gfxpayload setting) switches the video
 * card to a graphics mode and tells us where the framebuffer is in the
 * Multiboot information. This file
 *   - draws pixels, rectangles, bitmaps and text on it for programs,
 *   - and runs the kernel's 80x25 text console on it: the console keeps
 *     writing 16-bit text cells like it does in VGA text mode, into a RAM
 *     buffer, and gfx_console_flush() paints the cells that changed.
 * Without a framebuffer (plain VGA text mode) none of this is active and the
 * console writes to the VGA text memory as before.
 */
#include <stdint.h>
#include <stddef.h>
#include "../include/gfx.h"
#include "../include/multiboot.h"
#include "../include/mouse.h"

extern const uint8_t gfx_font8x16[256][16];
extern const uint16_t gfx_font10x20[256][20];
extern const uint16_t gfx_font12x24[256][24];
extern const uint16_t gfx_font14x28[256][28];
extern const uint16_t gfx_font16x32[256][32];
extern uint32_t get_uptime_ms(void);

#define COLS 80
#define ROWS 25
#define GLYPH_W 8   /* the API font (gfx_draw_text) */
#define GLYPH_H 16

static struct {
    int active;
    uint8_t* fb;
    uint32_t w, h, pitch, bpp;
    uint8_t rp, rs, gp, gs, bp, bs;      /* position and size of the colour fields */
    int identity;                         /* 32 bpp laid out exactly as 0x00RRGGBB */
} G;

/* ---- pixels ---- */

uint32_t gfx_pixel(uint32_t rgb)
{
    uint32_t r = (rgb >> 16) & 0xFF, g = (rgb >> 8) & 0xFF, b = rgb & 0xFF;
    if (G.identity) return rgb & 0x00FFFFFFu;
    return ((r >> (8 - G.rs)) << G.rp) | ((g >> (8 - G.gs)) << G.gp) | ((b >> (8 - G.bs)) << G.bp);
}

static inline void px_store(uint8_t* p, uint32_t v)
{
    switch (G.bpp) {
    case 32: *(volatile uint32_t*)p = v; break;
    case 24: p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); break;
    default: *(volatile uint16_t*)p = (uint16_t)v; break;               /* 15 / 16 */
    }
}

static inline uint32_t bytes_pp(void) { return (G.bpp + 7) / 8; }

int gfx_available(void) { return G.active; }
uint32_t gfx_width(void) { return G.active ? G.w : 0; }
uint32_t gfx_height(void) { return G.active ? G.h : 0; }
uint32_t gfx_pitch(void) { return G.active ? G.pitch : 0; }
uint32_t gfx_bpp(void) { return G.active ? G.bpp : 0; }
void* gfx_framebuffer(void) { return G.active ? (void*)G.fb : (void*)0; }

void gfx_put_pixel(int x, int y, uint32_t rgb)
{
    if (!G.active || x < 0 || y < 0 || (uint32_t)x >= G.w || (uint32_t)y >= G.h) return;
    px_store(G.fb + (uint32_t)y * G.pitch + (uint32_t)x * bytes_pp(), gfx_pixel(rgb));
}

static void fill_packed(int x, int y, int w, int h, uint32_t v)
{
    int row, i;
    uint32_t bpp = bytes_pp();
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > (int)G.w) w = (int)G.w - x;
    if (y + h > (int)G.h) h = (int)G.h - y;
    if (w <= 0 || h <= 0) return;
    for (row = 0; row < h; row++) {
        uint8_t* p = G.fb + (uint32_t)(y + row) * G.pitch + (uint32_t)x * bpp;
        if (G.bpp == 32) {
            uint32_t n = (uint32_t)w;
            __asm__ volatile ("rep stosl" : "+D"(p), "+c"(n) : "a"(v) : "memory", "cc");
        } else {
            for (i = 0; i < w; i++) { px_store(p, v); p += bpp; }
        }
    }
}

void gfx_fill_rect(int x, int y, int w, int h, uint32_t rgb)
{
    if (!G.active) return;
    fill_packed(x, y, w, h, gfx_pixel(rgb));
}

void gfx_blit(const uint32_t* src, int src_pitch, int dx, int dy, int w, int h)
{
    int row, i;
    uint32_t bpp = bytes_pp();
    if (!G.active || !src || w <= 0 || h <= 0) return;
    if (dx < 0) { src -= dx; w += dx; dx = 0; }
    if (dy < 0) { src -= dy * src_pitch; h += dy; dy = 0; }
    if (dx + w > (int)G.w) w = (int)G.w - dx;
    if (dy + h > (int)G.h) h = (int)G.h - dy;
    if (w <= 0 || h <= 0) return;
    for (row = 0; row < h; row++) {
        const uint32_t* s = src + (uint32_t)row * (uint32_t)src_pitch;
        uint8_t* p = G.fb + (uint32_t)(dy + row) * G.pitch + (uint32_t)dx * bpp;
        if (G.identity) {
            uint32_t n = (uint32_t)w;
            __asm__ volatile ("rep movsl" : "+D"(p), "+S"(s), "+c"(n) : : "memory", "cc");
        } else {
            for (i = 0; i < w; i++) { px_store(p, gfx_pixel(s[i])); p += bpp; }
        }
    }
}

/* ---- text ---- */

struct font {
    int w, h;
    const uint8_t* b8;         /* 8-pixel-wide font: one byte per row, or ... */
    const uint16_t* b16;       /* ... 16-bit rows, the leftmost pixel is bit 15 */
};

static const struct font fonts[] = {
    {  8, 16, &gfx_font8x16[0][0], 0 },
    { 10, 20, 0, &gfx_font10x20[0][0] },
    { 12, 24, 0, &gfx_font12x24[0][0] },
    { 14, 28, 0, &gfx_font14x28[0][0] },
    { 16, 32, 0, &gfx_font16x32[0][0] },
};
#define NFONTS ((int)(sizeof fonts / sizeof fonts[0]))

static inline uint16_t font_row(const struct font* f, uint8_t ch, int r)
{
    if (f->b8) return (uint16_t)((uint16_t)f->b8[ch * f->h + r] << 8);
    return f->b16[ch * f->h + r];
}

/* draw one glyph of font f, scaled by `scale`, clipped to the screen */
static void draw_glyph(const struct font* f, int x, int y, uint8_t ch, uint32_t fg, int has_bg,
                       uint32_t bg, int scale)
{
    int r, c, sy, sx;
    uint32_t bpp = bytes_pp();
    for (r = 0; r < f->h; r++) {
        uint16_t bits = font_row(f, ch, r);
        for (sy = 0; sy < scale; sy++) {
            int py = y + r * scale + sy;
            uint8_t* p;
            if (py < 0 || (uint32_t)py >= G.h) continue;
            p = G.fb + (uint32_t)py * G.pitch;
            for (c = 0; c < f->w; c++) {
                int on = (bits & (0x8000 >> c)) != 0;
                if (!on && !has_bg) continue;
                for (sx = 0; sx < scale; sx++) {
                    int px = x + c * scale + sx;
                    if (px < 0 || (uint32_t)px >= G.w) continue;
                    px_store(p + (uint32_t)px * bpp, on ? fg : bg);
                }
            }
        }
    }
}

void gfx_draw_text(int x, int y, const char* s, uint32_t fg, uint32_t bg)
{
    uint32_t pf, pb = 0;
    int has_bg = !(bg & GFX_NOBG);
    if (!G.active || !s) return;
    pf = gfx_pixel(fg);
    if (has_bg) pb = gfx_pixel(bg);
    for (; *s; s++, x += GLYPH_W) draw_glyph(&fonts[0], x, y, (uint8_t)*s, pf, has_bg, pb, 1);
}

/* ---- the text console ---- */

static uint16_t shadow[COLS * ROWS];      /* what the console has written */
static uint16_t drawn[COLS * ROWS];       /* what is on the screen (0xFFFF = unknown) */
static int con_on = 0, scale = 1, ox = 0, oy = 0;
static const struct font* con_font = &fonts[0];
static int cur_cell = 0, cur_vis = 1, cur_fg = 7, cur_drawn = -1, cur_drawn_fg = -1;
static int blink_phase = 1;
static uint32_t blink_last = 0;

static const uint32_t vga_pal[16] = {      /* the standard VGA text-mode palette */
    0x000000, 0x0000AA, 0x00AA00, 0x00AAAA, 0xAA0000, 0xAA00AA, 0xAA5500, 0xAAAAAA,
    0x555555, 0x5555FF, 0x55FF55, 0x55FFFF, 0xFF5555, 0xFF55FF, 0xFFFF55, 0xFFFFFF
};

uint16_t* gfx_console_shadow(void) { return shadow; }
int gfx_console_active(void) { return con_on; }

static void draw_cell(int i, int is_cursor)
{
    uint16_t v = shadow[i];
    uint8_t ch = (uint8_t)(v & 0xFF), attr = (uint8_t)(v >> 8);
    uint32_t fg = gfx_pixel(vga_pal[attr & 0x0F]);
    uint32_t bg = gfx_pixel(vga_pal[(attr >> 4) & 0x0F]);
    int x = ox + (i % COLS) * con_font->w * scale;
    int y = oy + (i / COLS) * con_font->h * scale;
    if (is_cursor) {
        /* block cursor: the cell in the cursor colour, the character cut out of it */
        uint32_t cc = gfx_pixel(vga_pal[cur_fg & 0x0F]);
        bg = cc;
        fg = gfx_pixel(vga_pal[(attr >> 4) & 0x0F]);
    }
    draw_glyph(con_font, x, y, ch, fg, 1, bg, scale);
}

void gfx_console_enable(int on)
{
    int i;
    if (!G.active) return;
    if (!on) { con_on = 0; return; }
    /* the font and integer scale that make the 80x25 grid fill most of the screen */
    {
        int fi, sc, best = -1;
        long best_area = 0;
        con_font = &fonts[0];
        scale = 1;
        for (fi = 0; fi < NFONTS; fi++)
            for (sc = 1; sc <= 8; sc++) {
                int cw = COLS * fonts[fi].w * sc, ch = ROWS * fonts[fi].h * sc;
                long area = (long)cw * ch;
                if (cw > (int)G.w || ch > (int)G.h) continue;
                if (area > best_area || (area == best_area && sc < scale)) {
                    best_area = area; best = fi; scale = sc;
                }
            }
        if (best >= 0) con_font = &fonts[best];
        else scale = 1;
    }
    ox = ((int)G.w - COLS * con_font->w * scale) / 2;
    oy = ((int)G.h - ROWS * con_font->h * scale) / 2;
    fill_packed(0, 0, (int)G.w, (int)G.h, gfx_pixel(0x000000));
    for (i = 0; i < COLS * ROWS; i++) drawn[i] = 0xFFFF;
    cur_drawn = -1;
    con_on = 1;
    gfx_console_flush();
}

void gfx_console_set_cursor(int cell, int visible, uint8_t fg_attr)
{
    if (cell != cur_cell) { blink_phase = 1; blink_last = get_uptime_ms(); }
    cur_cell = cell;
    cur_vis = visible;
    cur_fg = fg_attr & 0x0F;
}

void gfx_console_flush(void)
{
    int i, want, redraw_cursor = 0;
    if (!con_on) return;
    want = (cur_vis && blink_phase && cur_cell >= 0 && cur_cell < COLS * ROWS) ? cur_cell : -1;

    if (cur_drawn >= 0 && (cur_drawn != want || cur_drawn_fg != cur_fg)) {
        drawn[cur_drawn] = 0xFFFF;                      /* the old cursor cell goes back to plain */
        if (cur_drawn == want) redraw_cursor = 1;
    }
    if (want >= 0 && (cur_drawn != want || cur_drawn_fg != cur_fg)) redraw_cursor = 1;

    for (i = 0; i < COLS * ROWS; i++) {
        if (drawn[i] != shadow[i]) {
            draw_cell(i, i == want);
            drawn[i] = shadow[i];
            if (i == want) redraw_cursor = 0;
        }
    }
    if (want >= 0 && redraw_cursor) { draw_cell(want, 1); drawn[want] = shadow[want]; }
    cur_drawn = want;
    cur_drawn_fg = cur_fg;
}

/* blink the cursor while the system is idle (waiting for a key) */
void gfx_console_idle(void)
{
    uint32_t now;
    if (!con_on) return;
    now = get_uptime_ms();
    if (now - blink_last >= 530) {
        blink_last = now;
        blink_phase ^= 1;
        gfx_console_flush();
    }
}

/* ---- start-up ---- */

/* sane colour fields? (position/size pairs for red, green, blue) */
static int ci_valid(const uint8_t* c, uint32_t bpp)
{
    int i;
    for (i = 0; i < 6; i += 2) {
        if (c[i + 1] < 1 || c[i + 1] > 8) return 0;
        if ((uint32_t)c[i] + c[i + 1] > bpp) return 0;
    }
    return 1;
}

int gfx_init(uint32_t mb_magic, uint32_t mb_addr)
{
    multiboot_info_t* mbi;
    uint32_t bpp;
    G.active = 0;
    if (mb_magic != MULTIBOOT_BOOTLOADER_MAGIC || !mb_addr) return 0;
    mbi = (multiboot_info_t*)(uintptr_t)mb_addr;
    if (!(mbi->flags & MULTIBOOT_FLAG_FRAMEBUFFER)) return 0;
    if (mbi->framebuffer_type != 1) return 0;                    /* direct RGB only */
    if ((mbi->framebuffer_addr >> 32) != 0) return 0;            /* not reachable from 32-bit code */
    bpp = mbi->framebuffer_bpp;
    if (bpp != 15 && bpp != 16 && bpp != 24 && bpp != 32) return 0;
    if (mbi->framebuffer_width < COLS * GLYPH_W || mbi->framebuffer_height < ROWS * GLYPH_H) return 0;

    G.fb = (uint8_t*)(uintptr_t)(uint32_t)mbi->framebuffer_addr;
    G.w = mbi->framebuffer_width;
    G.h = mbi->framebuffer_height;
    G.pitch = mbi->framebuffer_pitch;
    G.bpp = bpp;
    {
        /* The colour fields: where GRUB writes them (offset 112), where the
         * Multiboot text puts them (110), else the usual layout for this depth. */
        const uint8_t* base = (const uint8_t*)mbi;
        const uint8_t* ci = base + 112;
        uint8_t dflt[6];
        if (!ci_valid(ci, bpp)) ci = base + 110;
        if (!ci_valid(ci, bpp)) {
            if (bpp == 16)      { dflt[0] = 11; dflt[1] = 5; dflt[2] = 5; dflt[3] = 6; dflt[4] = 0; dflt[5] = 5; }
            else if (bpp == 15) { dflt[0] = 10; dflt[1] = 5; dflt[2] = 5; dflt[3] = 5; dflt[4] = 0; dflt[5] = 5; }
            else                { dflt[0] = 16; dflt[1] = 8; dflt[2] = 8; dflt[3] = 8; dflt[4] = 0; dflt[5] = 8; }
            ci = dflt;
        }
        G.rp = ci[0]; G.rs = ci[1];
        G.gp = ci[2]; G.gs = ci[3];
        G.bp = ci[4]; G.bs = ci[5];
    }
    G.identity = (bpp == 32 && G.rp == 16 && G.rs == 8 && G.gp == 8 && G.gs == 8 && G.bp == 0 && G.bs == 8);
    G.active = 1;
    mouse_set_bounds((int)G.w, (int)G.h);
    return 1;
}
