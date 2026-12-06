#ifndef GFX_H
#define GFX_H

#include <stdint.h>

/* Graphics: a linear framebuffer set up by the boot loader (GRUB's gfxpayload),
 * with a text console drawn on it and a small drawing API for programs.
 *
 * Colours given to the functions below are 0xRRGGBB. When no framebuffer was
 * handed over (plain VGA text mode), gfx_available() is 0 and every drawing
 * call does nothing. */

#define GFX_NOBG 0x80000000u            /* as a background colour: leave the pixels alone */

int      gfx_available(void);
uint32_t gfx_width(void);
uint32_t gfx_height(void);
uint32_t gfx_pitch(void);               /* bytes per row */
uint32_t gfx_bpp(void);                 /* 15, 16, 24 or 32 */

/* The framebuffer itself, for programs that draw straight into it, and the
 * conversion from 0xRRGGBB to what a pixel of this mode looks like in memory
 * (for 32 bpp it is the identity). */
void*    gfx_framebuffer(void);
uint32_t gfx_pixel(uint32_t rgb);

void gfx_put_pixel(int x, int y, uint32_t rgb);
void gfx_fill_rect(int x, int y, int w, int h, uint32_t rgb);

/* Copy a w x h block of 0xRRGGBB pixels (src_pitch pixels per row) to (dx, dy). */
void gfx_blit(const uint32_t* src, int src_pitch, int dx, int dy, int w, int h);

/* 8x16 text with the built-in font, code page 437. fg/bg are 0xRRGGBB, bg may be GFX_NOBG. */
void gfx_draw_text(int x, int y, const char* s, uint32_t fg, uint32_t bg);

/* The kernel text console on the framebuffer. Turn it off while a program owns
 * the screen; turning it on again repaints the console. */
void gfx_console_enable(int on);
int  gfx_console_active(void);

/* ---- used by the kernel itself ---- */
int       gfx_init(uint32_t mb_magic, uint32_t mb_addr);
uint16_t* gfx_console_shadow(void);                      /* 80x25 text cells the console writes into */
void      gfx_console_set_cursor(int cell, int visible, uint8_t fg_attr);
void      gfx_console_flush(void);
void      gfx_console_idle(void);                        /* blink, called while waiting for a key */

#endif
