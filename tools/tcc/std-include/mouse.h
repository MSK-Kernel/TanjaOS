#ifndef MOUSE_H
#define MOUSE_H

#include <stdint.h>

/* PS/2 mouse. Nothing is touched until a program calls mouse_enable(1), so the
 * keyboard-only behaviour of the system does not change. Packets are collected
 * while the system waits for keys and on the timer tick, so a program only has to
 * ask for the current state. */

#define MOUSE_LEFT   1
#define MOUSE_RIGHT  2
#define MOUSE_MIDDLE 4

int  mouse_enable(int on);                  /* 1 = a mouse answered, 0 = none (or switched off) */
int  mouse_available(void);
void mouse_get(int* x, int* y, int* buttons);
void mouse_set_position(int x, int y);
void mouse_set_bounds(int width, int height);   /* x in [0, width), y in [0, height) */

/* used by the kernel's keyboard code: a byte that came from the mouse port */
void mouse_feed(uint8_t byte);

#endif
