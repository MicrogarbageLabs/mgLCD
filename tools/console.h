/* ============================================================
 *  console.h — a text terminal as a surface in an hxui window
 *
 *  The terminal is Microgarbage OS's own (term/term.h), so it understands what
 *  that OS's programs send, and isn't a general one; it's drawn here with a
 *  font of the PC's. With the mouse, as PuTTY has it: dragging selects, and
 *  copies; the right button pastes; a program that asks for the mouse gets it
 *  instead, and then Shift selects. Ctrl+Shift+C and V too, Ctrl and + - 0 for
 *  the letters' size, and the wheel or Shift+Page Up to look back.
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#ifndef MGCONSOLE_CONSOLE_H
#define MGCONSOLE_CONSOLE_H

#include "hxui.h"

#include <stdbool.h>
#include <stddef.h>

typedef struct Console Console;

/* ---- from the window's thread ---- */

Console *console_new(hxu_surface *parent, hxu_anchor a, hxu_unit l, hxu_unit t, hxu_unit r, hxu_unit b, hxu_font *mono);
void console_free(Console *c);
hxu_surface *console_surface(Console *c);
/* Blank, for a new connection; on: what's typed is taken. */
void console_start(Console *c);
void console_stop(Console *c);

/* ---- from the connection's, between those two ---- */

void   console_write(Console *c, const void *data, size_t bytes);
/* What's been typed, to send; a little at a time, for the board to keep up. */
size_t console_read(Console *c, void *out, size_t max);
/* As if typed. */
void   console_type(Console *c, const char *text, size_t bytes);
/* True: it's another size than at the last call, or this is the first. */
bool   console_resized(Console *c, unsigned *cols, unsigned *rows);

#endif /* MGCONSOLE_CONSOLE_H */
