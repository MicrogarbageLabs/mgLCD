/* ============================================================
 *  console.c — see console.h. Public domain (CC0). No warranty.
 *
 *  The mutex is for the terminal and what's typed: the connection's thread
 *  writes what came, the window's draws it and types.
 * ============================================================ */
#include "console.h"
#include "keymap.h"

#include "gfx/display.h"
#include "term/term.h"

#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

enum { LETTERS = 16, SMALLEST = 8, BIGGEST = 40, HISTORY = 5000, MARGIN = 6, WHEEL = 3, TYPED = 1 << 16 };

typedef struct { int row, col; } Place;    /* row: of the screen; less than 0 is the past */

struct Console {
    hxu         *ui;
    hxu_surface *surface;
    hxu_font    *font;
    int          size;                     /* of the letters, in dp */
    int          cell_w, cell_h, ascent;
    uint32_t     rgb[256];
    bool         on, focus;
    pthread_mutex_t mutex;
    Term         term;
    TermCell    *cells;
    atomic_bool  posted;
    bool         new_size;
    /* A selection: from the cell it began at to the one it's at now. */
    bool         selecting, selected;
    Place        from, to;
    int          wheel;
    uint8_t     *typed;                    /* a ring: more than the terminal's own, for pasting */
    size_t       typed_at, typed_count;
};

static void lock(Console *c)   { pthread_mutex_lock(&c->mutex); }
static void unlock(Console *c) { pthread_mutex_unlock(&c->mutex); }

/* ---- what's typed. With the mutex ---- */

static void type(Console *c, const void *data, size_t n) {
    const uint8_t *from = data;
    if (!c->on || n > TYPED - c->typed_count) return;
    while (n--) c->typed[(c->typed_at + c->typed_count++) % TYPED] = *from++;
}

/* The terminal's answers and keys go the same way. */
static void collect(Console *c) {
    uint8_t  b[TERM_INPUT];
    unsigned n = term_read(&c->term, b, sizeof b);
    type(c, b, n);
}

/* ---- its size ---- */

static void measure(Console *c) {
    hxu_text_metrics m = hxu_text_measure(c->font, HXU_DP(c->size), "M", 1);
    c->cell_w = (int)(HXU_TO_DP(m.width) + 0.5f);
    c->cell_h = (int)(HXU_TO_DP(m.ascent) + HXU_TO_DP(m.descent) + 0.99f);
    c->ascent = (int)(HXU_TO_DP(m.ascent) + 0.5f);
}

static void fit(Console *c) {
    hxu_rect b = hxu_bounds(c->surface);
    int cols = (int)(HXU_TO_DP(b.w) - 2 * MARGIN) / c->cell_w, rows = (int)(HXU_TO_DP(b.h) - 2 * MARGIN) / c->cell_h;
    cols = cols < 10 ? 10 : cols > 500 ? 500 : cols;
    rows = rows < 2 ? 2 : rows > 200 ? 200 : rows;
    lock(c);
    if (!c->cells || cols != c->term.cols || rows != c->term.rows) {
        size_t    n = TERM_CELLS(cols, rows, HISTORY);
        TermCell *cells = malloc(n * sizeof *cells);
        if (cells && (c->cells ? term_resize(&c->term, cols, rows, HISTORY, cells, n)
                               : term_init(&c->term, cols, rows, HISTORY, cells, n))) {
            free(c->cells);
            c->cells = cells;
            c->new_size = true;
            c->selected = c->selecting = false;
        } else {
            free(cells);
        }
    }
    unlock(c);
    hxu_invalidate(c->surface);
}

static void letters(Console *c, int size) {
    c->size = size < SMALLEST ? SMALLEST : size > BIGGEST ? BIGGEST : size;
    measure(c);
    fit(c);
}

/* ---- drawing ---- */

static hxu_color color(const Console *c, uint8_t i) { return 0xFF000000u | c->rgb[i]; }

static bool is_selected(const Console *c, int row, int col) {
    Place a = c->from, b = c->to;
    if (!c->selected) return false;
    if (b.row < a.row || (b.row == a.row && b.col < a.col)) { Place t = a; a = b; b = t; }
    row -= c->term.view;
    return (row > a.row || (row == a.row && col >= a.col)) && (row < b.row || (row == b.row && col <= b.col));
}

/* Blocks are drawn to the cell's edges, for the pictures made of them; a font's
 * may not be. False: it's for the font. */
static bool draw_block(hxu_canvas *c, hxu_rect r, uint32_t u, hxu_color fg) {
    hxu_rect p = r;
    hxu_unit w = HXU_DP((int)HXU_TO_DP(r.w) / 2), h = HXU_DP((int)HXU_TO_DP(r.h) / 2);
    switch (u) {
    case 0x2588: break;
    case 0x2580: p.h = h; break;
    case 0x2584: p.y += h; p.h -= h; break;
    case 0x258C: p.w = w; break;
    case 0x2590: p.x += w; p.w -= w; break;
    case 0x2591: fg = (fg & 0xFFFFFFu) | 0x40000000u; break;
    case 0x2592: fg = (fg & 0xFFFFFFu) | 0x80000000u; break;
    case 0x2593: fg = (fg & 0xFFFFFFu) | 0xC0000000u; break;
    default: return false;
    }
    hxu_fill(c, p, 0, fg);
    return true;
}

static int utf8(char *to, uint32_t u) {
    if (u < 0x80) { to[0] = (char)u; return 1; }
    if (u < 0x800) { to[0] = (char)(0xC0 | (u >> 6)); to[1] = (char)(0x80 | (u & 0x3F)); return 2; }
    to[0] = (char)(0xE0 | (u >> 12));
    to[1] = (char)(0x80 | ((u >> 6) & 0x3F));
    to[2] = (char)(0x80 | (u & 0x3F));
    return 3;
}

static void draw_cursor(const Console *c, hxu_canvas *to, hxu_rect r, hxu_color fg) {
    int shape = c->term.cursor_shape;
    if (!c->focus)                     hxu_stroke(to, r, 0, HXU_DP(1), fg);
    else if (shape == 3 || shape == 4) hxu_fill(to, (hxu_rect){ r.x, r.y + r.h - HXU_DP(2), r.w, HXU_DP(2) }, 0, fg);
    else if (shape >= 5)               hxu_fill(to, (hxu_rect){ r.x, r.y, HXU_DP(2), r.h }, 0, fg);
}

static void draw(hxu_surface *s, hxu_canvas *to) {
    Console *c = hxu_user(s);
    if (!c->cells) return;
    lock(c);
    const Term *t = &c->term;
    hxu_fill(to, hxu_bounds(s), 0, color(c, 0));
    for (int row = 0; row < t->rows; row++) {
        hxu_unit y = HXU_DP(MARGIN + row * c->cell_h);
        uint8_t  run_bg = 0;
        int      run = 0;
        /* The backgrounds first: a letter may lean into the next cell. */
        for (int pass = 0; pass < 2; pass++)
            for (int col = 0; col <= t->cols; col++) {
                uint8_t  fg = 7, bg = 0;
                TermCell k = { ' ', 7, 0, 0 };
                bool     cursor = false, block = false, picked = false;
                if (col < t->cols) {
                    k = term_cell(t, row, col);
                    cursor = (k.attrs & TERM_CURSOR) != 0;
                    block = cursor && c->focus && t->cursor_shape <= 2;
                    if (!block) k.attrs &= (uint8_t)~TERM_CURSOR;
                    term_cell_colors(&k, &fg, &bg);
                    picked = is_selected(c, row, col);
                    if (picked) { uint8_t x = fg; fg = bg; bg = x == bg ? 7 : x; }
                }
                hxu_rect r = { HXU_DP(MARGIN + col * c->cell_w), y, HXU_DP(c->cell_w), HXU_DP(c->cell_h) };
                if (!pass) {
                    if (bg != run_bg || col == t->cols) {
                        if (run_bg) hxu_fill(to, (hxu_rect){ HXU_DP(MARGIN + run * c->cell_w), y, HXU_DP((col - run) * c->cell_w), r.h }, 0, color(c, run_bg));
                        run = col;
                        run_bg = bg;
                    }
                    continue;
                }
                if (col == t->cols) break;
                uint32_t u = term_unicode(k.ch);
                if (u != ' ' && !draw_block(to, r, u, color(c, fg))) {
                    char text[4];
                    hxu_draw_text(to, c->font, HXU_DP(c->size), r.x, y + HXU_DP(c->ascent), text, utf8(text, u), color(c, fg));
                }
                if (k.attrs & TERM_UNDERLINE) hxu_fill(to, (hxu_rect){ r.x, y + HXU_DP(c->ascent + 1), r.w, HXU_DP(1) }, 0, color(c, fg));
                if (cursor && !block) draw_cursor(c, to, r, color(c, fg));
            }
    }
    if (t->view) {                         /* how far back this is */
        int      all = t->kept + t->rows;
        float    high = HXU_TO_DP(hxu_bounds(s).h);
        float    bar = high * (float)t->rows / (float)all;
        float    top = high * (float)(t->kept - t->view) / (float)all;
        hxu_fill(to, (hxu_rect){ hxu_bounds(s).w - HXU_DP(5), HXU_DP(top), HXU_DP(4), HXU_DP(bar < 12 ? 12 : bar) }, HXU_DP(2), HXU_RGB(120, 124, 134));
    }
    if (!c->on) hxu_fill(to, hxu_bounds(s), 0, HXU_RGBA(28, 28, 32, 140));
    unlock(c);
}

/* ---- copying and pasting ---- */

static void copy(Console *c) {
    lock(c);
    const Term *t = &c->term;
    size_t most = ((size_t)t->cols * 3 + 1) * (size_t)t->rows + 1, n = 0;
    char  *text = c->selected ? malloc(most) : NULL;
    /* What's in sight of it: looking back further while selecting isn't for this. */
    for (int row = 0; text && row < t->rows; row++) {
        size_t last = n;
        bool   any = false;
        for (int col = 0; col < t->cols; col++) {
            if (!is_selected(c, row, col)) continue;
            uint32_t u = term_unicode(term_cell(t, row, col).ch);
            n += (size_t)utf8(text + n, u);
            any = true;
            if (u != ' ') last = n;
        }
        n = last;
        if (any) text[n++] = '\n';
    }
    unlock(c);
    if (n) hxu_clipboard_set(c->ui, text, (int)(n - 1));
    free(text);
}

/* Line ends as Enter; and nothing that isn't text, so that what's pasted can't
 * hold a key that the user didn't see. */
static void paste(Console *c) {
    size_t n = 0, out = 0;
    char  *text = hxu_clipboard_get(c->ui, &n);
    if (!text) return;
    for (size_t i = 0; i < n; i++) {
        uint8_t b = (uint8_t)text[i];
        if (b == '\n' && i && text[i - 1] == '\r') continue;
        if (b == '\n') b = '\r';
        if ((b < 32 && b != '\r' && b != '\t') || b == 127) continue;
        text[out++] = (char)b;
    }
    lock(c);
    if (c->term.view) term_look(&c->term, -c->term.view);
    type(c, text, out);
    unlock(c);
    hxu_free(text);
    hxu_invalidate(c->surface);
}

/* ---- the keys and the mouse ---- */

static unsigned mods_of(unsigned m) {
    return (m & HXU_MOD_SHIFT ? INPUT_SHIFT : 0u) | (m & HXU_MOD_CTRL ? INPUT_CTRL : 0u) | (m & HXU_MOD_ALT ? INPUT_ALT : 0u) |
           (m & HXU_MOD_SUPER ? INPUT_GUI : 0u);
}

static int key_down(Console *c, const hxu_key *k) {
    bool ctrl = (k->mods & HXU_MOD_CTRL) != 0, shift = (k->mods & HXU_MOD_SHIFT) != 0, alt = (k->mods & HXU_MOD_ALT) != 0;
    if (ctrl && shift && k->key == 'c') { copy(c); return 1; }
    if ((ctrl && shift && k->key == 'v') || (shift && !ctrl && k->key == HXU_KEY_INSERT)) { paste(c); return 1; }
    if (ctrl && !alt && (k->key == '=' || k->key == '+')) { letters(c, c->size + 1); return 1; }
    if (ctrl && !alt && !shift && k->key == '-') { letters(c, c->size - 1); return 1; }
    if (ctrl && !alt && k->key == '0') { letters(c, LETTERS); return 1; }
    bool printable = k->key >= 32 && k->key < 127;
    if (printable && (ctrl == alt)) return 0;              /* its text comes of its own; AltGr is both */
    InputEvent e;
    memset(&e, 0, sizeof e);
    e.kind = k->repeat ? INPUT_REPEAT : INPUT_DOWN;
    e.key = usage_of(k->key);
    e.mods = (uint8_t)mods_of(k->mods);
    if (!e.key) return 0;
    lock(c);
    c->selected = false;
    (void)term_key(&c->term, &e);
    collect(c);
    unlock(c);
    hxu_invalidate(c->surface);
    return 1;
}

static int text_typed(Console *c, const hxu_text *t) {
    if ((uint8_t)t->utf8[0] < 32 || t->utf8[0] == 127) return 1;     /* Enter and such: keys */
    lock(c);
    c->selected = false;
    if (c->term.view) term_look(&c->term, -c->term.view);
    type(c, t->utf8, strlen(t->utf8));
    unlock(c);
    hxu_invalidate(c->surface);
    return 1;
}

static Place place(const Console *c, const hxu_pointer *p) {
    int col = (int)(HXU_TO_DP(p->x) - MARGIN) / c->cell_w, row = (int)(HXU_TO_DP(p->y) - MARGIN) / c->cell_h;
    col = col < 0 ? 0 : col >= c->term.cols ? c->term.cols - 1 : col;
    row = row < 0 ? 0 : row >= c->term.rows ? c->term.rows - 1 : row;
    return (Place){ row, col };
}

static int pointer(Console *c, int type_, const hxu_pointer *p) {
    bool     shift = (p->mods & HXU_MOD_SHIFT) != 0, copied = false, pasted = false;
    unsigned mods = mods_of(p->mods);
    int      button = p->button;
    if (!c->cells) return 0;
    lock(c);
    Place at = place(c, p);
    Place there = { at.row - c->term.view, at.col };
    if (type_ == HXU_EV_WHEEL) {
        c->wheel += p->wheel_y;
        for (; c->wheel <= -120 || c->wheel >= 120; c->wheel += c->wheel < 0 ? 120 : -120) {
            bool up = c->wheel < 0;
            if (shift || !c->on || !term_mouse(&c->term, up ? TERM_MOUSE_WHEEL_UP : TERM_MOUSE_WHEEL_DOWN, 0, at.row, at.col, mods))
                term_look(&c->term, up ? WHEEL : -WHEEL);
        }
    } else if (c->selecting) {
        if (type_ != HXU_EV_POINTER_DOWN) {
            if (there.row != c->from.row || there.col != c->from.col) c->selected = true;
            c->to = there;
        }
        if (type_ == HXU_EV_POINTER_UP) { c->selecting = false; copied = c->selected; }
    } else if (!shift && c->on &&
               term_mouse(&c->term, type_ == HXU_EV_POINTER_DOWN ? TERM_MOUSE_DOWN : type_ == HXU_EV_POINTER_UP ? TERM_MOUSE_UP
                                                                                                             : TERM_MOUSE_MOVE,
                          button, at.row, at.col, mods)) {
        c->selected = false;
    } else if (type_ == HXU_EV_POINTER_DOWN && button == HXU_BUTTON_LEFT) {
        c->selecting = true;
        c->selected = false;
        c->from = c->to = there;
    } else if (type_ == HXU_EV_POINTER_DOWN) {
        pasted = true;
    }
    collect(c);
    unlock(c);
    if (copied) copy(c);
    if (pasted) paste(c);
    if (type_ != HXU_EV_POINTER_MOVE || c->selecting) hxu_invalidate(c->surface);
    return 1;
}

static int events(hxu_surface *s, hxu_event *e) {
    Console *c = hxu_user(s);
    switch (e->type) {
    case HXU_EV_POINTER_DOWN: hxu_capture(s); hxu_focus(s); return pointer(c, (int)e->type, e->data);
    case HXU_EV_POINTER_UP:
    case HXU_EV_POINTER_MOVE:
    case HXU_EV_WHEEL:    return pointer(c, (int)e->type, e->data);
    case HXU_EV_KEY_DOWN: return key_down(c, e->data);
    case HXU_EV_TEXT:     return text_typed(c, e->data);
    case HXU_EV_FOCUS:    c->focus = true; hxu_invalidate(s); return 0;
    case HXU_EV_BLUR:     c->focus = false; hxu_invalidate(s); return 0;
    case HXU_EV_RESIZE:   fit(c); return 0;
    case HXU_EV_ENTER:    hxu_set_cursor(c->ui, HXU_CURSOR_TEXT); return 0;
    case HXU_EV_LEAVE:    hxu_set_cursor(c->ui, HXU_CURSOR_ARROW); return 0;
    default:              return 0;
    }
}

/* ---- */

Console *console_new(hxu_surface *parent, hxu_anchor a, hxu_unit l, hxu_unit t, hxu_unit r, hxu_unit b, hxu_font *mono) {
    Console *c = calloc(1, sizeof *c);
    if (!c) return NULL;
    c->typed = malloc(TYPED);
    c->ui = hxu_surface_ui(parent);
    c->font = mono;
    c->size = LETTERS;
    pthread_mutex_init(&c->mutex, NULL);
    Display d;
    memset(&d, 0, sizeof d);
    display_default_palette(&d);
    memcpy(c->rgb, d.palette, sizeof c->rgb);
    c->rgb[0] = 0x101114;                  /* not quite black, as the window isn't */
    measure(c);
    c->surface = hxu_surface_new(parent, &(hxu_surface_desc){
        .name = "terminal", .anchor = a, .l = l, .t = t, .r = r, .b = b,
        .flags = HXU_FOCUSABLE | HXU_CLIP, .draw = draw, .on = events, .user = c });
    if (!c->surface || !c->typed) { free(c->typed); free(c); return NULL; }
    return c;
}

void console_free(Console *c) {
    if (!c) return;
    pthread_mutex_destroy(&c->mutex);
    free(c->cells);
    free(c->typed);
    free(c);
}

hxu_surface *console_surface(Console *c) { return c->surface; }

void console_start(Console *c) {
    fit(c);
    lock(c);
    static const char k_reset[] = "\x1b" "c\x1b[2J\x1b[3J";
    term_write(&c->term, k_reset, sizeof k_reset - 1);
    term_read(&c->term, (uint8_t[TERM_INPUT]){ 0 }, TERM_INPUT);
    c->typed_count = 0;
    c->on = c->new_size = true;
    c->selected = c->selecting = false;
    unlock(c);
    hxu_invalidate(c->surface);
}

void console_stop(Console *c) {
    lock(c);
    c->on = false;
    c->typed_count = 0;
    unlock(c);
    hxu_invalidate(c->surface);
}

/* ---- the connection's thread ---- */

static void show(hxu *ui, void *arg) {
    Console *c = arg;
    (void)ui;
    atomic_store(&c->posted, false);
    hxu_invalidate(c->surface);
}

void console_write(Console *c, const void *data, size_t bytes) {
    lock(c);
    term_write(&c->term, data, bytes);
    if (!c->selecting) c->selected = false;
    collect(c);                            /* its answers, to questions */
    bool hold = c->term.hold;              /* in the middle of a frame: the rest is on its way */
    unlock(c);
    if (!hold && !atomic_exchange(&c->posted, true) && hxu_post(c->ui, show, c) != 0) atomic_store(&c->posted, false);
}

size_t console_read(Console *c, void *out, size_t max) {
    uint8_t *to = out;
    size_t   n = 0;
    lock(c);
    for (; n < max && c->typed_count; n++, c->typed_count--) {
        to[n] = c->typed[c->typed_at];
        c->typed_at = (c->typed_at + 1) % TYPED;
    }
    unlock(c);
    return n;
}

void console_type(Console *c, const char *text, size_t bytes) { lock(c); type(c, text, bytes); unlock(c); }

bool console_resized(Console *c, unsigned *cols, unsigned *rows) {
    lock(c);
    bool was = c->new_size;
    c->new_size = false;
    *cols = (unsigned)c->term.cols;
    *rows = (unsigned)c->term.rows;
    unlock(c);
    return was;
}
