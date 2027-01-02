/* ============================================================
 *  lcd.h — a dot-matrix display as a surface in an hxui window
 *
 *  A backend for gfx/display.h: each pixel is a square of the window's,
 *  with a gap between them, as big as fits. The window's thread owns it;
 *  another thread draws on the Display. Public domain (CC0). No warranty.
 * ============================================================ */
#ifndef MGCONSOLE_LCD_H
#define MGCONSOLE_LCD_H

#include "gfx/display.h"
#include "hxui.h"

typedef struct Lcd Lcd;
extern const DisplayBackend lcd_backend;       /* ctx: an Lcd */

/* All from the window's thread. It fills the anchor's place, and centres the
 * panel there. on_key has every key's event while it has the focus. */
Lcd *lcd_new(hxu_surface *parent, hxu_anchor a, hxu_unit l, hxu_unit t, hxu_unit r, hxu_unit b,
             int (*on_key)(const hxu_key *k, bool down), void (*on_blur)(void));
void lcd_free(Lcd *w);
hxu_surface *lcd_surface(Lcd *w);

/* A panel of this size, blank. Only while nothing draws on it. */
bool lcd_start(Lcd *w, const DisplayInfo *info);
/* Nothing draws on it any more; it shows what it did, dimmed. */
void lcd_stop(Lcd *w);
/* The root's "wake" event. */
void lcd_wake(Lcd *w);

void lcd_dots(Lcd *w, bool on);                /* a gap between them; on unless told */
void lcd_toggle_changed(Lcd *w);               /* outlines what each frame changed */

#endif /* MGCONSOLE_LCD_H */
