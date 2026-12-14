/* PS/2 mouse (the auxiliary device of the keyboard controller).
 *
 * Off until a program calls mouse_enable(1). The keyboard code reads the
 * controller's data port; when the status register says a byte came from the
 * mouse it hands the byte to mouse_feed(), which assembles the 3-byte packets
 * and tracks an absolute position clamped to the bounds.
 */
#include <stdint.h>
#include "../include/mouse.h"

extern uint32_t get_uptime_ms(void);

static inline void outb(uint16_t port, uint8_t v) { __asm__ volatile ("outb %0, %1" : : "a"(v), "Nd"(port)); }
static inline uint8_t inb(uint16_t port) { uint8_t r; __asm__ volatile ("inb %1, %0" : "=a"(r) : "Nd"(port)); return r; }

static int enabled = 0;
static int px = 0, py = 0, buttons = 0;
static int bound_w = 640, bound_h = 400;
static uint8_t pkt[3];
static int pkt_n = 0;

static int wait_write(void) {                 /* input buffer empty: we may write */
    uint32_t t = get_uptime_ms();
    while (inb(0x64) & 2) if (get_uptime_ms() - t > 100) return -1;
    return 0;
}

static int wait_read(void) {                  /* output buffer full: a byte is waiting */
    uint32_t t = get_uptime_ms();
    while (!(inb(0x64) & 1)) if (get_uptime_ms() - t > 100) return -1;
    return 0;
}

/* throw away whatever the controller is holding (stale key releases, the late
 * ACK of an earlier command, mouse packets still streaming in) */
static void flush_output(void) {
    int n;
    for (n = 0; n < 64 && (inb(0x64) & 1); n++) inb(0x60);
}

/* a command to the mouse itself (through the controller); 1 = it acknowledged.
 * Reads until a real ACK (0xFA) shows up: while the mouse is streaming, the first
 * byte in the buffer is usually a packet byte, and taking that for the answer
 * leaves the real ACK behind to corrupt the next controller command. */
static int mouse_cmd(uint8_t c) {
    uint32_t t;
    flush_output();
    if (wait_write()) return 0;
    outb(0x64, 0xD4);
    if (wait_write()) return 0;
    outb(0x60, c);
    t = get_uptime_ms();
    while (get_uptime_ms() - t <= 100) {
        if (inb(0x64) & 1) {
            uint8_t r = inb(0x60);
            if (r == 0xFA) return 1;
            if (r == 0xFE) return 0;        /* resend request: give up */
        }
    }
    return 0;
}

void mouse_set_bounds(int w, int h) {
    if (w > 0) bound_w = w;
    if (h > 0) bound_h = h;
    if (px >= bound_w) px = bound_w - 1;
    if (py >= bound_h) py = bound_h - 1;
}

void mouse_set_position(int x, int y) {
    px = x < 0 ? 0 : (x >= bound_w ? bound_w - 1 : x);
    py = y < 0 ? 0 : (y >= bound_h ? bound_h - 1 : y);
}

int mouse_available(void) { return enabled; }

int mouse_enable(int on)
{
    uint32_t fl;
    uint8_t cfg;
    int ok;
    if (!on) {
        if (enabled) {
            __asm__ volatile ("pushf; pop %0; cli" : "=r"(fl));
            mouse_cmd(0xF5);                            /* stop reporting */
            flush_output();
            if (fl & 0x200) __asm__ volatile ("sti");
        }
        enabled = 0;
        return 0;
    }
    if (enabled) return 1;

    __asm__ volatile ("pushf; pop %0; cli" : "=r"(fl));
    flush_output();                                     /* a stale byte would be read as the config */
    if (wait_write() == 0) outb(0x64, 0xA8);            /* enable the auxiliary port */
    if (wait_write() == 0) outb(0x64, 0xAE);            /* make sure the keyboard port is on */
    flush_output();
    if (wait_write() == 0) outb(0x64, 0x20);            /* read the controller configuration */
    cfg = wait_read() == 0 ? inb(0x60) : 0x47;
    cfg &= (uint8_t)~0x30;                              /* keyboard + aux clocks on */
    cfg &= (uint8_t)~0x02;                              /* no aux interrupt: we poll */
    if (wait_write() == 0) outb(0x64, 0x60);
    if (wait_write() == 0) outb(0x60, cfg);
    ok = mouse_cmd(0xF6);                               /* defaults */
    if (ok) ok = mouse_cmd(0xF4);                       /* start reporting */
    if (fl & 0x200) __asm__ volatile ("sti");
    flush_output();
    pkt_n = 0;
    enabled = ok;
    return ok;
}

void mouse_get(int* x, int* y, int* b)
{
    if (x) *x = px;
    if (y) *y = py;
    if (b) *b = buttons;
}

void mouse_feed(uint8_t byte)
{
    int dx, dy;
    if (!enabled) return;
    if (pkt_n == 0 && !(byte & 0x08)) return;           /* out of step: wait for a packet header */
    pkt[pkt_n++] = byte;
    if (pkt_n < 3) return;
    pkt_n = 0;
    if (pkt[0] & 0xC0) return;                          /* overflow: drop the packet */
    dx = (int)pkt[1] - ((pkt[0] & 0x10) ? 256 : 0);
    dy = (int)pkt[2] - ((pkt[0] & 0x20) ? 256 : 0);
    buttons = pkt[0] & 7;
    mouse_set_position(px + dx, py - dy);               /* the mouse reports "up" as positive */
}
