/* ============================================================
 *  lcd.c — see lcd.h. Public domain (CC0). No warranty.
 *
 *  present() runs on the thread that draws. It posts the frame to the
 *  window's thread, which copies what changed and says so (display_sent)
 *  once the window has drawn it: that's the pace. One frame is in flight
 *  at a time.
 * ============================================================ */
#include "lcd.h"

#include <stdlib.h>
#include <string.h>

enum { PAPER = 0xB4C2A2, INK = 0x1F2A24, MOST_SCALE = 16 };

typedef struct {
    Display       *display;            /* NULL: no frame */
    const uint8_t *pixels;
    uint32_t       stride;
    const GfxRect *rects;
    unsigned       count;
} Frame;

struct Lcd {
    hxu         *ui;
    hxu_surface *surface;
    int        (*on_key)(const hxu_key *k, bool down);
    void       (*on_blur)(void);
    DisplayInfo  info;
    uint32_t     palette[256];         /* the drawing thread's */
    Frame        next;                 /* the drawing thread's, until show() is posted */
    /* The window's thread only: */
    Frame        now;
    uint32_t     rgb[256];
    uint8_t     *shown;                /* a byte a pixel: all that's on the panel */
    hxu_image   *image;                /* that, scaled up */
    uint8_t     *block;                /* a part of it, R G B A */
    int          scale;
    uint64_t     due;                  /* when to stop waiting for the window to be drawn */
    bool         on, dots, show_changed;
    GfxRect      last[GFX_DIRTY_MAX];
    unsigned     last_count;
};

/* ---- the window's thread ---- */

static void put_dot(const Lcd *w, uint8_t *at, size_t row, uint32_t c, uint32_t gap) {
    int  s = w->scale;
    bool dots = w->dots && s >= 3;
    for (int y = 0; y < s; y++, at += row)
        for (int x = 0; x < s; x++) {
            uint32_t v = dots && (x == s - 1 || y == s - 1) ? gap : c;
            at[x * 4 + 0] = (uint8_t)(v >> 16);
            at[x * 4 + 1] = (uint8_t)(v >> 8);
            at[x * 4 + 2] = (uint8_t)v;
            at[x * 4 + 3] = 255;
        }
}

static void paint(Lcd *w, GfxRect r) {
    int    s = w->scale, cols = r.x1 - r.x0, rows = r.y1 - r.y0;
    size_t row = (size_t)cols * (size_t)s * 4u;
    bool   lcd = w->info.format == GFX_1BIT || w->info.grey;      /* not a colour one */
    if (!w->image || cols <= 0 || rows <= 0) return;
    for (int y = 0; y < rows; y++) {
        const uint8_t *src = w->shown + (size_t)(r.y0 + y) * w->info.width + r.x0;
        uint8_t       *at = w->block + (size_t)y * (size_t)s * row;
        for (int x = 0; x < cols; x++, at += (size_t)s * 4u) {
            uint32_t c = w->rgb[src[x]];
            put_dot(w, at, row, c, lcd ? PAPER : (c >> 1) & 0x7F7F7F);
        }
    }
    hxu_image_update(w->image, r.x0 * s, r.y0 * s, cols * s, rows * s, w->block, 0);
}

/* As big as fits: a new image if that changed. */
static void fit(Lcd *w) {
    if (!w->shown) return;
    hxu_rect b = hxu_bounds(w->surface);
    int across = (int)(HXU_TO_DP(b.w) - 16) / w->info.width, down = (int)(HXU_TO_DP(b.h) - 16) / w->info.height;
    int s = across < down ? across : down;
    s = s < 1 ? 1 : s > MOST_SCALE ? MOST_SCALE : s;
    if (s == w->scale && w->image) return;
    if (w->image) hxu_image_free(w->image);
    free(w->block);
    w->scale = s;
    w->image = hxu_image_new(w->ui, w->info.width * s, w->info.height * s, NULL);
    w->block = malloc((size_t)w->info.width * w->info.height * (size_t)s * (size_t)s * 4u);
    if (!w->block && w->image) { hxu_image_free(w->image); w->image = NULL; }
    paint(w, (GfxRect){ 0, 0, (int16_t)w->info.width, (int16_t)w->info.height });
    hxu_invalidate(w->surface);
}

static void done(Lcd *w) {
    Display *d = w->now.display;
    w->now.display = NULL;
    display_sent(d);                   /* the other thread may present again at once */
}

static void show(hxu *ui, void *arg) {
    Lcd *w = arg;
    if (!w->next.display) return;      /* lcd_stop came first */
    w->now = w->next;
    w->next.display = NULL;
    memcpy(w->rgb, w->palette, sizeof w->rgb);
    for (unsigned i = 0; i < w->now.count; i++) {
        GfxRect r = w->now.rects[i];
        for (int y = r.y0; y < r.y1; y++) {
            const uint8_t *src = w->now.pixels + (size_t)y * w->now.stride;
            uint8_t       *to = w->shown + (size_t)y * w->info.width;
            if (w->info.format == GFX_8BIT) memcpy(to + r.x0, src + r.x0, (size_t)(r.x1 - r.x0));
            else for (int x = r.x0; x < r.x1; x++) to[x] = (uint8_t)(src[x >> 3] >> (7 - (x & 7)) & 1);
        }
        paint(w, r);
        w->last[i] = r;
    }
    w->last_count = w->now.count;
    hxu_invalidate(w->surface);
    w->due = hxu_time_us(ui) + 100000; /* a minimized window isn't drawn */
    hxu_wake_at(ui, w->due);
}

void lcd_wake(Lcd *w) {
    if (!w->now.display) return;
    if (hxu_time_us(w->ui) < w->due) hxu_wake_at(w->ui, w->due);
    else done(w);
}

static void draw(hxu_surface *s, hxu_canvas *c) {
    Lcd *w = hxu_user(s);
    if (w->image) {
        /* On whole pixels, so that the dots come out even. */
        hxu_rect b = hxu_bounds(s);
        int      k = w->scale, pw = w->info.width * k, ph = w->info.height * k;
        hxu_unit x = HXU_DP(((int)HXU_TO_DP(b.w) - pw) / 2), y = HXU_DP(((int)HXU_TO_DP(b.h) - ph) / 2);
        hxu_draw_image(c, w->image, (hxu_rect){ x, y, HXU_DP(pw), HXU_DP(ph) }, w->on ? 0xFFFFFFFFu : 0x60FFFFFFu);
        for (unsigned i = 0; w->show_changed && i < w->last_count; i++) {
            GfxRect r = w->last[i];
            hxu_stroke(c, (hxu_rect){ x + HXU_DP(r.x0 * k), y + HXU_DP(r.y0 * k), HXU_DP((r.x1 - r.x0) * k),
                                      HXU_DP((r.y1 - r.y0) * k) }, 0, HXU_DP(2), HXU_RGB(255, 64, 64));
        }
    }
    if (w->now.display) done(w);
}

static int events(hxu_surface *s, hxu_event *e) {
    Lcd *w = hxu_user(s);
    switch (e->type) {
    case HXU_EV_KEY_DOWN: return w->on_key(e->data, true);
    case HXU_EV_KEY_UP:   return w->on_key(e->data, false);
    case HXU_EV_BLUR:     w->on_blur(); return 0;
    case HXU_EV_RESIZE:   fit(w); return 0;
    default:              return 0;
    }
}

/* ---- the drawing thread ---- */

static bool present(void *ctx, Display *d, const uint8_t *pixels, uint32_t stride,
                    const GfxRect *changed, unsigned count) {
    Lcd *w = ctx;
    w->next = (Frame){ d, pixels, stride, changed, count };
    return hxu_post(w->ui, show, w) == 0;
}

static uint32_t between(unsigned v) {                      /* 0: the LCD's ink, 255: its paper */
    uint32_t c = 0;
    for (int at = 0; at < 24; at += 8)
        c |= (((uint32_t)INK >> at & 255u) * (255u - v) + ((uint32_t)PAPER >> at & 255u) * v) / 255u << at;
    return c;
}

/* Nothing is in flight when it changes, so nobody is reading it. */
static void palette(void *ctx, const uint32_t *rgb) {
    Lcd *w = ctx;
    if (w->info.format == GFX_1BIT) return;
    for (int i = 0; i < 256; i++) w->palette[i] = w->info.grey ? between(rgb[i] & 255u) : rgb[i];
}

const DisplayBackend lcd_backend = { present, palette, NULL };

/* ---- */

Lcd *lcd_new(hxu_surface *parent, hxu_anchor a, hxu_unit l, hxu_unit t, hxu_unit r, hxu_unit b,
             int (*on_key)(const hxu_key *k, bool down), void (*on_blur)(void)) {
    Lcd *w = calloc(1, sizeof *w);
    if (!w) return NULL;
    w->ui = hxu_surface_ui(parent);
    w->on_key = on_key;
    w->on_blur = on_blur;
    w->dots = true;
    w->surface = hxu_surface_new(parent, &(hxu_surface_desc){
        .name = "lcd", .anchor = a, .l = l, .t = t, .r = r, .b = b,
        .flags = HXU_FOCUSABLE, .draw = draw, .on = events, .user = w });
    if (!w->surface) { free(w); return NULL; }
    return w;
}

void lcd_free(Lcd *w) {
    if (!w) return;
    if (w->image) hxu_image_free(w->image);
    free(w->block);
    free(w->shown);
    free(w);
}

hxu_surface *lcd_surface(Lcd *w) { return w->surface; }

bool lcd_start(Lcd *w, const DisplayInfo *info) {
    size_t pixels = (size_t)info->width * info->height;
    uint8_t *shown = malloc(pixels);
    if (!shown) return false;
    free(w->shown);
    w->shown = shown;
    w->info = *info;
    /* What a display starts as: paper in 1 bit and grey, else black. */
    memset(shown, info->grey && info->format == GFX_8BIT ? 255 : 0, pixels);
    for (unsigned i = 0; i < 256; i++) w->palette[i] = info->grey ? between(i) : 0;
    if (info->format == GFX_1BIT) { w->palette[0] = PAPER; w->palette[1] = INK; }
    memcpy(w->rgb, w->palette, sizeof w->rgb);
    w->last_count = 0;
    w->on = true;
    if (w->image) { hxu_image_free(w->image); w->image = NULL; }
    fit(w);
    hxu_invalidate(w->surface);
    return w->image != NULL;
}

void lcd_stop(Lcd *w) {
    w->now.display = w->next.display = NULL;
    w->on = false;
    hxu_invalidate(w->surface);
}

void lcd_dots(Lcd *w, bool on) { w->dots = on; }
void lcd_toggle_changed(Lcd *w) { w->show_changed = !w->show_changed; hxu_invalidate(w->surface); }
