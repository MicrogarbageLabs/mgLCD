/* mgConsole — a board's LCD and keyboard, in a window on the PC.
 *
 * It starts with what to connect to, as PuTTY does: pick a serial port and
 * press Open. The board on it is asked what the port is (ask.h); if it
 * can be a screen, a hello makes it one (gfx/display_link.h).
 * The board says what LCD it has, and the window is that. Its keys go back.
 * Disconnecting gives the port back to a terminal. All of it goes through the
 * secure channel if the board wants that (channel.h).
 *
 * That may be a character LCD (gfx/text_lcd.h): lines of text, which are drawn
 * here as such a display looks, a few pixels to each of its dots.
 *
 * The window is the main thread's. A connection is a thread of its own,
 * which opens the port, asks, reads, draws on a Display whose backend is the
 * window's lcd.c, and sends the keys.
 *
 * Public domain (CC0). No warranty. */

#include "ask.h"
#include "channel.h"
#include "console.h"
#include "keymap.h"
#include "lcd.h"

#include "hxui.h"
#include "input/input.h"
#include "input/input_events.h"
#include "vm/host_platform.h"

#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { LCD_DOT = 4 };                  /* pixels to a character LCD's dot, if they fit */
enum { MOST = 640 * 480, CARD_W = 560, CARD_H = 380, FIELD = 120, STATUS = 34, ROW = 30, ITEMS = 24, MODE_Y = 98 };

/* ---- what can be picked ---- */

typedef struct { const char *name; uint16_t width, height; uint8_t format, grey; } Screen;
static Screen g_screens[ITEMS] = {
    { "The board's own",              0,   0, 0,        0 },
    { "128 x 64, black and white",  128,  64, GFX_1BIT, 0 },
    { "240 x 240, colour",          240, 240, GFX_8BIT, 0 },
    { "320 x 240, colour",          320, 240, GFX_8BIT, 0 },
    { "320 x 240, 16 greys",        320, 240, GFX_8BIT, 4 },
    { "320 x 240, black and white", 320, 240, GFX_1BIT, 0 },
    { "400 x 240, black and white", 400, 240, GFX_1BIT, 0 },
    { "640 x 480, black and white", 640, 480, GFX_1BIT, 0 },
    /* A character LCD: columns, rows, and how many characters programs can draw. */
    { "16 x 2 characters",           16,   2, LINK_TEXT, 8 },
    { "20 x 4 characters",           20,   4, LINK_TEXT, 8 },
    { "40 x 2 characters",           40,   2, LINK_TEXT, 8 },
    { "8 x 1 characters",             8,   1, LINK_TEXT, 8 },
    { "16 x 2 characters, none to draw", 16, 2, LINK_TEXT, 0 },
};
static const char *g_programs[ITEMS] = { "", "menu", "panel", "demo", "keys", "lcd", "shell", "snake" };
static SerialInfo  g_ports[ITEMS];
static SerialInfo  g_given;            /* --port, if it isn't one of those: a link to one, or a pty */

enum { PORT, SCREEN, PROGRAM, COMBOS };
typedef struct {
    const char  *name, *label;
    int          y;                    /* dp, on the card */
    int          count, picked;        /* picked: -1 for none */
    hxu_surface *surface;
} Combo;
static Combo g_combo[COMBOS] = {
    { "port",    "Serial port",  58, 0, -1, NULL },
    { "screen",  "Screen",      138, 13,  0, NULL },
    { "program", "Program",     178, 8,  0, NULL },
};

/* ---- the window ---- */

static hxu         *g_ui;
static hxu_font    *g_font, *g_mono;
static hxu_surface *g_card, *g_button, *g_status, *g_leave, *g_menu;
static Lcd         *g_lcd;
static Console     *g_console;
static atomic_bool  g_terminal;        /* this connection is one: g_console, and not g_lcd */
static hxu_surface *g_mode;            /* Display or Terminal: */
static bool         g_want_terminal;   /* as picked, for a fast port */
static bool         g_slow_display;    /* and for a slow one: a character LCD, and not a terminal */
static bool         g_known_slow;      /* this connection's port, before it was asked */
static bool         g_by_switch;       /* a screen was asked for on the command line: then it's tried anyway */
static char         g_slow[sizeof g_ports[0].path];        /* a port that said it's slow, when it was asked */
static int          g_open = -1;       /* the combo whose menu is open */
static int          g_hot = -1;        /* the item the pointer or the arrows are on */
static char         g_says[400];
static enum { PLAIN, GOOD, BAD } g_tone;
static uint64_t     g_next_look;

/* ---- the connection ---- */

static enum { OFF, CONNECTING, ON, ENDING } g_state;       /* the window's thread's */
static bool         g_closing;
static pthread_t    g_thread;
static atomic_bool  g_stop;
static char         g_path[128];
static LinkHello    g_hello;
static DisplayInfo  g_info;            /* the board's screen: written before `connected` is posted */
static atomic_int   g_ready;           /* `connected` is done: 1, there's a screen; -1, there can't be */
static bool         g_text;            /* it's a character LCD, this one; g_info is what it's drawn on */
static TextLcdInfo  g_text_info;
static TextLcd      g_text_lcd;
static TextLcdView  g_text_view;
static int          g_dot;
static bool         g_dots = true;
static Display      g_display;
static uint8_t      g_buffer[2][GFX_BYTES(MOST, 1, 8)];
static atomic_uint  g_frames, g_bytes; /* since it connected */
static char         g_kind[220];       /* the port, in words: written before `connected` is posted */
static bool         g_was_slow;        /* the port said so; before `ended` is */
static char         g_why[400];        /* why it ended, "" if asked to; before `ended` is */
static int          g_result;

/* Keys to the board: the window's thread puts them in, the connection's
 * takes them out. Usage 0 is the keyboard itself, in or out. */
static struct { uint8_t usage, down; } g_keys[256];
static atomic_uint  g_keys_in, g_keys_out;
static bool         g_secure_only;     /* --secure */
static const char  *g_type;            /* --type's text, still to go */
static const InputLayout *g_layout = &input_layout_us;

static void connected(hxu *ui, void *arg);
static void ended(hxu *ui, void *arg);

static bool stopping(void) { return atomic_load(&g_stop); }

static bool send_keys(Channel *s) {
    uint8_t packet[LINK_HEADER + 2];
    while (atomic_load(&g_keys_out) != atomic_load(&g_keys_in)) {
        unsigned at = atomic_load(&g_keys_out) % 256u;
        uint8_t  data[2] = { g_keys[at].usage, g_keys[at].down };
        unsigned n = data[0] ? link_packet(packet, LINK_KEY, data, 2) : link_packet(packet, LINK_PLUG, data + 1, 1);
        atomic_fetch_add(&g_keys_out, 1);
        if (!channel_write(s, packet, n)) return false;
    }
    return true;
}

/* The next of --type's keys, one every 50 ms, each down and up. */
static void type_next(Channel *s, uint32_t now) {
    static const char    k_names[] = "ntebudlr";
    static const uint8_t k_usages[] = { INPUT_KEY_ENTER, INPUT_KEY_TAB, INPUT_KEY_ESCAPE, INPUT_KEY_BACKSPACE,
                                        INPUT_KEY_UP, INPUT_KEY_DOWN, INPUT_KEY_LEFT, INPUT_KEY_RIGHT };
    static uint32_t next;
    if (!g_type || !*g_type) return;
    if (!next) next = now + 500;
    if ((int32_t)(now - next) < 0) return;
    next = now + 50;
    char    c = *g_type++;
    uint8_t usage = 0, packet[LINK_HEADER + 2];
    bool    shift = false;
    if (c == '\\' && *g_type) {
        const char *at = strchr(k_names, c = *g_type++);
        if (at) usage = k_usages[at - k_names];
    }
    for (int k = 0; !usage && k < INPUT_LAYOUT_KEYS; k++) {
        shift = g_layout->shift[k] == (uint8_t)c && g_layout->plain[k] != (uint8_t)c;
        if (shift || g_layout->plain[k] == (uint8_t)c) usage = (uint8_t)(INPUT_LAYOUT_FIRST + k);
    }
    if (!usage) return;
    const uint8_t keys[4][2] = { { INPUT_KEY_LEFT_SHIFT, 1 }, { usage, 1 }, { usage, 0 }, { INPUT_KEY_LEFT_SHIFT, 0 } };
    for (int i = shift ? 0 : 1; i < (shift ? 4 : 3); i++) (void)channel_write(s, packet, link_packet(packet, LINK_KEY, keys[i], 2));
}

/* What the board's screen is, from its welcome. False: it can't be shown. */
static bool read_welcome(const LinkReader *r) {
    int w, h;
    g_info = (DisplayInfo){ .align_x = 1, .align_y = 1 };
    g_text = r->type == LINK_TEXT_WELCOME;
    if (!g_text)
        return link_read_welcome(r->data, r->bytes, &g_info) && g_info.width >= 16 && g_info.height >= 16 &&
               g_info.width <= 2048 && g_info.height <= 2048 && (g_info.format == GFX_1BIT || g_info.format == GFX_8BIT) &&
               (g_info.width + 31) / 32 * 32 * g_info.height <= MOST;
    if (!link_read_text_welcome(r->data, r->bytes, &g_text_info) ||
        !text_lcd_init(&g_text_lcd, &g_text_info, &text_lcd_view, &g_text_view)) return false;
    for (g_dot = LCD_DOT; g_dot; g_dot--) {
        text_lcd_view_size(&g_text_info, g_dot, &w, &h);
        if (w <= 2048 && (w + 31) / 32 * 32 * h <= MOST) break;
    }
    g_info.width = (uint16_t)w;
    g_info.height = (uint16_t)h;
    g_info.format = GFX_8BIT;
    g_info.grey = 8;
    return g_dot > 0;
}

/* Until it's stopped: NULL, or why it couldn't go on. */
static const char *talk_terminal(Channel *s, const LinkPort *port, const Early *early) {
    static uint8_t in[16384];
    static char    typed[256];
    size_t         typing = 0;
    for (const char *p = g_type ? g_type : ""; *p && typing < sizeof typed; p++) {
        static const char k_names[] = "nteb", k_bytes[] = "\r\t\x1b\x7f";
        const char *at = *p == '\\' && p[1] ? strchr(k_names, p[1]) : NULL;
        typed[typing++] = at ? k_bytes[at - k_names] : *p;
        if (at) p++;
    }
    while (hxu_post(g_ui, connected, NULL) != 0) host_platform_sleep_ms(1);
    while (!atomic_load(&g_ready)) {
        if (stopping()) return NULL;
        host_platform_sleep_ms(1);
    }
    if (!s->secure) console_write(g_console, early->bytes, early->count);
    uint32_t start = host_platform_monotonic_ms(NULL);
    while (!stopping()) {
        uint8_t  out[32], packet[LINK_SIZE_BYTES];   /* a little: the board reads a UART by hand */
        unsigned cols, rows;
        int      n = channel_read(s, in, sizeof in);
        if (n < 0) return channel_why(s);
        if (n) console_write(g_console, in, (size_t)n);
        atomic_fetch_add(&g_bytes, (unsigned)n);
        if (console_resized(g_console, &cols, &rows) && port->sizes &&
            !channel_write(s, packet, link_size(packet, cols, rows))) return channel_why(s);
        if (typing && host_platform_monotonic_ms(NULL) - start > 500) { console_type(g_console, typed, typing); typing = 0; }
        size_t k = console_read(g_console, out, sizeof out);
        if (k && !channel_write(s, out, k)) return channel_why(s);
    }
    return NULL;
}

static const char *talk(Channel *s) {
    static uint8_t    in[16384];
    static LinkReader reader;
    static LinkView   view;
    static char       why[LINK_PAYLOAD + 1];
    uint8_t     hello[LINK_HELLO_BYTES];
    bool        welcome = false;
    int         hellos = 1;
    uint32_t    asked = host_platform_monotonic_ms(NULL);
    memset(&reader, 0, sizeof reader);
    link_hello(hello, &g_hello);
    if (!channel_write(s, hello, sizeof hello)) return channel_why(s);
    while (!stopping()) {
        int n = channel_read(s, in, sizeof in);
        if (n < 0) return channel_why(s);
        for (int i = 0; i < n && !stopping(); i++) {
            LinkViewResult r;
            if (!link_read(&reader, in[i])) continue;
            if (reader.type == LINK_ERROR) {
                memcpy(why, reader.data, reader.bytes);
                why[reader.bytes] = 0;
                /* One from before character LCDs takes it for a strange screen. */
                if (g_hello.format == LINK_TEXT && strstr(why, "no memory for a screen"))
                    return "The board's firmware is too old for a character LCD: it needs a newer Microgarbage OS.";
                return why;
            }
            if ((reader.type == LINK_WELCOME || reader.type == LINK_TEXT_WELCOME) && !welcome) {
                if (!read_welcome(&reader)) return "The board's screen is one that mgConsole can't show.";
                while (hxu_post(g_ui, connected, NULL) != 0) host_platform_sleep_ms(1);
                while (!atomic_load(&g_ready)) {
                    if (stopping()) return NULL;
                    host_platform_sleep_ms(1);
                }
                if (atomic_load(&g_ready) < 0) return "No memory for a screen like that.";
                link_view_init(&view, &g_display);
                welcome = true;
            }
            if (!welcome) continue;        /* from before the hello */
            if (reader.type == LINK_ENDED) return "The program ended.";
            if (reader.type == LINK_SHOW) atomic_fetch_add(&g_frames, 1);
            while ((r = g_text ? link_text_packet(&g_text_lcd, reader.type, reader.data, reader.bytes)
                               : link_view_packet(&view, reader.type, reader.data, reader.bytes)) == LINK_VIEW_BUSY) {
                if (stopping()) return NULL;
                host_platform_sleep_ms(1);
            }
            if (r == LINK_VIEW_BAD) return "What the board sends makes no sense.";
        }
        uint32_t now = host_platform_monotonic_ms(NULL);
        if (welcome) {
            atomic_fetch_add(&g_bytes, (unsigned)n);
            if (!send_keys(s)) return channel_why(s);
            type_next(s, now);
        } else if (now - asked > 1500) {
            if (++hellos > 3) return "The board didn't answer the request for a screen.";
            if (!channel_write(s, hello, sizeof hello)) return channel_why(s);
            asked = now;
        }
    }
    return NULL;
}

static void *run(void *arg) {
    (void)arg;
    g_why[0] = 0;
    Serial *s = serial_open(g_path);
    if (!s) {
        snprintf(g_why, sizeof g_why, "%s can't be used: %s.", g_path, serial_error());
    } else {
        LinkPort  port;
        static Early early;
        AskResult r = port_ask(s, &port, stopping, &early);
        if (r == ASK_OK) snprintf(g_kind, sizeof g_kind, "%s, %s", port.board, port.name);
        /* It turns out to be slow, and nobody picked an LCD that would do there. */
        if (r == ASK_OK && !port.fast && !g_known_slow && !g_by_switch && g_hello.format != LINK_TEXT) g_terminal = true;
        if (r == ASK_GONE && !stopping()) {
            snprintf(g_why, sizeof g_why, "The port has gone.");
        } else if (r == ASK_SILENT) {
            snprintf(g_why, sizeof g_why, "No answer: it isn't a Microgarbage board, or its firmware is too old to say what the port is.");
        } else if (r == ASK_OK && !g_terminal && !port.fast && !port.screen) {
            snprintf(g_why, sizeof g_why, "That's a slow serial port (%s, %u bits/s). Pick one of the board's own USB ports, or give the board newer firmware.",
                     port.name, (unsigned)port.bits_per_second);
        } else if (r == ASK_OK && !g_terminal && port.fast && !port.screen) {
            snprintf(g_why, sizeof g_why, "That port is fast, but the board's screen is on another one: this is %s.", port.name);
        } else if (r == ASK_OK) {
            static Channel c;
            if (!port.fast) snprintf(g_kind, sizeof g_kind, "%s, %s, slow", port.board, port.name);
            g_was_slow = !port.fast;
            const char *why = !port.secure && g_secure_only ? "That port isn't encrypted, and --secure was asked for."
                                                            : channel_open(&c, s, &port, false, stopping);
            if (!why) {
                size_t n = strlen(g_kind);
                snprintf(g_kind + n, sizeof g_kind - n, c.paired ? ", now paired, encrypted" : c.secure ? ", encrypted" : ", NOT encrypted");
                why = g_terminal ? talk_terminal(&c, &port, &early) : talk(&c);
                if (!g_terminal && atomic_load(&g_ready)) channel_goodbye(&c);     /* it was a screen */
                channel_close(&c);
            }
            if (why && !stopping()) snprintf(g_why, sizeof g_why, "%s", why);
        }
        serial_close(s);
    }
    while (hxu_post(g_ui, ended, NULL) != 0) host_platform_sleep_ms(5);
    return NULL;
}

/* ---- connecting, from the window's thread ---- */

static void say(int tone, const char *text) {
    g_tone = tone;
    snprintf(g_says, sizeof g_says, "%s", text);
    hxu_invalidate(g_status);
    hxu_invalidate(g_card);
}

static hxu_surface *shown_surface(void) { return g_terminal ? console_surface(g_console) : lcd_surface(g_lcd); }

/* The card, or the screen: whichever it is has the keys. */
static void state(int s) {
    g_state = s;
    bool screen = s == ON || (s == ENDING && !(hxu_flags(shown_surface()) & HXU_HIDDEN));
    hxu_set_flags(lcd_surface(g_lcd), screen && !g_terminal ? 0 : HXU_HIDDEN, screen && !g_terminal ? HXU_HIDDEN : 0);
    hxu_set_flags(console_surface(g_console), screen && g_terminal ? 0 : HXU_HIDDEN, screen && g_terminal ? HXU_HIDDEN : 0);
    hxu_set_flags(g_leave, screen ? 0 : HXU_HIDDEN, screen ? HXU_HIDDEN : 0);
    hxu_set_flags(g_card, screen ? HXU_HIDDEN : 0, screen ? 0 : HXU_HIDDEN);
    hxu_focus(screen ? shown_surface() : g_card);
    hxu_invalidate(g_card);
    hxu_invalidate(g_button);
    hxu_invalidate(g_leave);
    hxu_invalidate(g_status);
}

static void key_to_board(uint8_t usage, bool down) {
    unsigned in = atomic_load(&g_keys_in);
    if (in - atomic_load(&g_keys_out) >= 256u) return;
    g_keys[in % 256u].usage = usage;
    g_keys[in % 256u].down = down;
    atomic_store(&g_keys_in, in + 1);
}

static uint8_t g_held[256 / 8];        /* what the board was told is down */
static bool    g_caps, g_unplugged;

/* A UART behind an adapter is known by the adapter's maker; any other by asking,
 * which waits for Open, as opening a port isn't harmless (serial.h). */
static bool is_slow(void) {
    int i = g_combo[PORT].picked;
    return !g_by_switch && i >= 0 && !g_ports[i].board && (g_ports[i].adapter || !strcmp(g_ports[i].path, g_slow));
}
static bool is_terminal(void) { return is_slow() ? !g_slow_display : g_want_terminal; }

/* What a list has now: a slow port's screens are the character LCDs, and the
 * board's own, which is one there. Which of them each row is, and how many. */
static int rows_of(int k, int which[ITEMS]) {
    int n = 0;
    for (int i = 0; i < g_combo[k].count; i++)
        if (k != SCREEN || !i || g_screens[i].format == LINK_TEXT || !is_slow()) which[n++] = i;
    return n;
}
static int picked_in(int k) {
    int i = g_combo[k].picked;
    return k == SCREEN && i > 0 && g_screens[i].format != LINK_TEXT && is_slow() ? 0 : i;
}

/* A terminal has no screen to pick, and its program is the shell. */
static void mode_changed(void) {
    bool t = is_terminal();
    for (int k = SCREEN; k <= PROGRAM; k++) hxu_set_flags(g_combo[k].surface, t ? HXU_HIDDEN : 0, t ? 0 : HXU_HIDDEN);
    hxu_invalidate(g_mode);
    hxu_invalidate(g_card);
}

static void connect_now(void) {
    const Screen *k = &g_screens[picked_in(SCREEN)];
    if (g_combo[PORT].picked < 0) { say(BAD, "Pick a serial port first."); return; }
    snprintf(g_path, sizeof g_path, "%s", g_ports[g_combo[PORT].picked].path);
    g_was_slow = false;
    g_terminal = is_terminal();
    g_known_slow = is_slow();
    g_hello = (LinkHello){ k->width, k->height, k->format, k->grey, 0, g_layout == &input_layout_uk, "" };
    snprintf(g_hello.program, sizeof g_hello.program, "%s", g_programs[g_combo[PROGRAM].picked]);
    atomic_store(&g_stop, false);
    atomic_store(&g_ready, 0);
    atomic_store(&g_frames, 0);
    atomic_store(&g_bytes, 0);
    atomic_store(&g_keys_out, atomic_load(&g_keys_in));
    memset(g_held, 0, sizeof g_held);
    g_caps = false;
    if (!g_unplugged) key_to_board(0, true);
    if (pthread_create(&g_thread, NULL, run, NULL) != 0) { say(BAD, "No thread."); return; }
    say(PLAIN, "Asking the port what it is...");
    state(CONNECTING);
}

static void disconnect(void) {
    atomic_store(&g_stop, true);
    state(ENDING);
}

static void connected(hxu *ui, void *arg) {
    (void)arg;
    if (g_state != CONNECTING) return;
    if (g_terminal) {
        state(ON);                         /* it has its size once it's shown */
        console_start(g_console);
        say(GOOD, g_kind);
        atomic_store(&g_ready, 1);
        return;
    }
    lcd_dots(g_lcd, g_dots && !g_text);    /* a character LCD's are in the picture */
    if (!lcd_start(g_lcd, &g_info) || !display_init(&g_display, &g_info, &lcd_backend, g_lcd, g_buffer[0], g_buffer[1]) ||
        (g_text && !text_lcd_view_init(&g_text_view, &g_text_info, &g_display, g_dot))) {
        atomic_store(&g_ready, -1);
        return;
    }
    char kind[80];
    if (g_info.grey) snprintf(kind, sizeof kind, "%u greys", 1u << g_info.grey);
    else             snprintf(kind, sizeof kind, "%s", g_info.format == GFX_8BIT ? "colour" : "black and white");
    size_t n = strlen(g_kind);
    if (g_text) snprintf(g_kind + n, sizeof g_kind - n, ".  %u x %u characters, %u to draw", (unsigned)g_text_info.cols,
                         (unsigned)g_text_info.rows, (unsigned)g_text_info.glyphs);
    else        snprintf(g_kind + n, sizeof g_kind - n, ".  %u x %u, %s", (unsigned)g_info.width, (unsigned)g_info.height, kind);
    say(GOOD, g_kind);
    state(ON);
    atomic_store(&g_ready, 1);
    g_next_look = hxu_time_us(ui) + 1000000;
    hxu_wake_at(ui, g_next_look);
}

static void ended(hxu *ui, void *arg) {
    (void)arg;
    pthread_join(g_thread, NULL);
    lcd_stop(g_lcd);
    console_stop(g_console);
    bool asked = g_state == ENDING;
    if (g_was_slow) snprintf(g_slow, sizeof g_slow, "%s", g_path);
    g_by_switch = false;
    state(OFF);
    mode_changed();
    g_next_look = hxu_time_us(ui);
    hxu_wake_at(ui, g_next_look);
    if (g_closing) { hxu_quit(ui, 0); return; }
    if (asked || !*g_why) say(PLAIN, "Disconnected.");
    else { say(BAD, g_why); g_result = 1; }
}

/* ---- the list of ports ---- */

/* Looks again, and keeps what was picked if it's still there. */
static void look_for_ports(void) {
    static SerialInfo now[ITEMS];
    Combo   *c = &g_combo[PORT];
    unsigned n = serial_list(now, ITEMS - 1);
    if (*g_given.path) now[n++] = g_given;
    if ((int)n == c->count && memcmp(now, g_ports, n * sizeof *now) == 0) return;
    char was[sizeof now[0].path] = "";
    if (c->picked >= 0) memcpy(was, g_ports[c->picked].path, sizeof was);
    memcpy(g_ports, now, n * sizeof *now);
    c->count = (int)n;
    c->picked = -1;
    for (unsigned i = 0; i < n; i++) if (*was && !strcmp(g_ports[i].path, was)) c->picked = (int)i;
    /* None yet: a board's first port, where the screen is. Never one of some other thing. */
    if (c->picked < 0 && n && g_ports[0].board) c->picked = 0;
    if (g_hot >= c->count && g_open == PORT) g_hot = -1;
    mode_changed();
    hxu_invalidate(c->surface);
    hxu_invalidate(g_menu);
}

static void item_text(int combo, int i, char *out, size_t size, char *note, size_t note_size) {
    *note = 0;
    if (combo == SCREEN)       snprintf(out, size, "%s", g_screens[i].name);
    else if (combo == PROGRAM) snprintf(out, size, "%s", *g_programs[i] ? g_programs[i] : "The board's choice");
    else {
        serial_describe(&g_ports[i], out, size);
        if (*g_ports[i].user)        snprintf(note, note_size, "in use by %s", g_ports[i].user);
        else if (g_ports[i].adapter) snprintf(note, note_size, "slow");
    }
}

/* ---- drawing ---- */

#define TEXT   HXU_RGB(226, 228, 232)
#define FAINT  HXU_RGB(146, 150, 160)
#define BOX    HXU_RGB(48, 50, 58)
#define EDGE   HXU_RGB(78, 82, 94)
#define ACCENT HXU_RGB(64, 124, 220)

/* Cut short, with dots, if it's wider than that. */
static hxu_unit text(hxu_canvas *c, hxu_unit x, hxu_unit base, hxu_unit width, const char *s, hxu_color color) {
    hxu_unit size = HXU_DP(14);
    if (!g_font || width <= 0) return 0;
    if (hxu_text_measure(g_font, size, s, -1).width <= width) return hxu_draw_text(c, g_font, size, x, base, s, -1, color);
    int n = (int)strlen(s);
    while (n > 0 && hxu_text_measure(g_font, size, s, n).width > width - HXU_DP(14)) n--;
    while (n > 0 && ((unsigned char)s[n] & 0xC0) == 0x80) n--;
    hxu_unit w = hxu_draw_text(c, g_font, size, x, base, s, n, color);
    return w + hxu_draw_text(c, g_font, size, x + w, base, "...", -1, color);
}

static void draw_combo(hxu_surface *s, hxu_canvas *c) {
    int      k = (int)((Combo *)hxu_user(s) - g_combo);
    hxu_rect b = hxu_bounds(s);
    char     what[300], note[60];
    hxu_fill(c, b, HXU_DP(4), BOX);
    hxu_stroke(c, b, HXU_DP(4), HXU_DP(1), g_open == k ? ACCENT : EDGE);
    if (picked_in(k) >= 0) {
        item_text(k, picked_in(k), what, sizeof what, note, sizeof note);
        hxu_unit w = *note ? hxu_text_measure(g_font, HXU_DP(14), note, -1).width + HXU_DP(10) : 0;
        text(c, HXU_DP(10), HXU_DP(20), b.w - HXU_DP(36) - w, what, TEXT);
        if (w) text(c, b.w - HXU_DP(26) - w + HXU_DP(5), HXU_DP(20), w, note, FAINT);
    } else {
        text(c, HXU_DP(10), HXU_DP(20), b.w - HXU_DP(36), g_combo[k].count ? "Pick a serial port" : "No serial ports: plug the board in", FAINT);
    }
    hxu_unit x = b.w - HXU_DP(16), y = b.h / 2;
    hxu_line(c, x - HXU_DP(4), y - HXU_DP(2), x, y + HXU_DP(2), HXU_DP(1.5), 1, FAINT);
    hxu_line(c, x, y + HXU_DP(2), x + HXU_DP(4), y - HXU_DP(2), HXU_DP(1.5), 1, FAINT);
}

static const char *const k_modes[] = { "Display", "Terminal" };

static void draw_mode(hxu_surface *s, hxu_canvas *c) {
    hxu_rect b = hxu_bounds(s);
    hxu_unit half = b.w / 2;
    bool     on = is_terminal();
    hxu_fill(c, b, HXU_DP(4), BOX);
    hxu_fill(c, (hxu_rect){ on ? half : 0, 0, half, b.h }, HXU_DP(4), ACCENT);
    hxu_stroke(c, b, HXU_DP(4), HXU_DP(1), EDGE);
    for (int i = 0; i < 2; i++) {
        hxu_unit w = hxu_text_measure(g_font, HXU_DP(14), k_modes[i], -1).width;
        text(c, half * i + (half - w) / 2, HXU_DP(20), half, k_modes[i], i == on ? TEXT : FAINT);
    }
}

static void draw_menu(hxu_surface *s, hxu_canvas *c) {
    hxu_rect b = hxu_bounds(s);
    if (g_open < 0) return;
    hxu_fill(c, b, HXU_DP(4), BOX);
    int which[ITEMS], n = rows_of(g_open, which);
    for (int i = 0; i < n; i++) {
        char     what[300], note[60];
        hxu_rect r = { HXU_DP(2), HXU_DP(2 + i * ROW), b.w - HXU_DP(4), HXU_DP(ROW) };
        item_text(g_open, which[i], what, sizeof what, note, sizeof note);
        if (i == g_hot) hxu_fill(c, r, HXU_DP(3), ACCENT);
        hxu_unit w = *note ? hxu_text_measure(g_font, HXU_DP(14), note, -1).width + HXU_DP(10) : 0;
        text(c, HXU_DP(10), r.y + HXU_DP(20), b.w - HXU_DP(20) - w, what, TEXT);
        if (w) text(c, b.w - w - HXU_DP(4), r.y + HXU_DP(20), w, note, i == g_hot ? TEXT : FAINT);
    }
    hxu_stroke(c, b, HXU_DP(4), HXU_DP(1), EDGE);
}

static void draw_button(hxu_surface *s, hxu_canvas *c) {
    static const char *const k_says[] = { "Open", "Stop", "Disconnect", "Stopping" };
    hxu_rect b = hxu_bounds(s);
    hxu_unit w = hxu_text_measure(g_font, HXU_DP(14), k_says[g_state], -1).width;
    hxu_fill(c, b, HXU_DP(4), g_state == OFF && g_combo[PORT].picked >= 0 ? ACCENT : BOX);
    hxu_stroke(c, b, HXU_DP(4), HXU_DP(1), EDGE);
    text(c, (b.w - w) / 2, HXU_DP(20), b.w, k_says[g_state], TEXT);
}

static const hxu_color k_tones[] = { FAINT, HXU_RGB(120, 200, 130), HXU_RGB(240, 130, 110) };

static void draw_status(hxu_surface *s, hxu_canvas *c) {
    if (g_state == ON || g_state == ENDING) text(c, HXU_DP(14), HXU_DP(22), hxu_bounds(s).w - HXU_DP(160), g_says, k_tones[g_tone]);
}

/* What to connect to, and what came of it, in two lines if it's long. */
static void draw_card(hxu_surface *s, hxu_canvas *c) {
    hxu_rect b = hxu_bounds(s);
    hxu_unit wide = b.w - HXU_DP(40);
    hxu_fill(c, b, HXU_DP(8), HXU_RGB(36, 38, 44));
    hxu_stroke(c, b, HXU_DP(8), HXU_DP(1), EDGE);
    text(c, HXU_DP(20), HXU_DP(34), wide, "Connect to a board", TEXT);
    bool t = is_terminal();
    for (int i = 0; i < (t ? SCREEN : COMBOS); i++) text(c, HXU_DP(20), HXU_DP(g_combo[i].y + 20), HXU_DP(FIELD - 24), g_combo[i].label, FAINT);
    text(c, HXU_DP(20), HXU_DP(MODE_Y + 20), HXU_DP(FIELD - 24), "Use it as", FAINT);
    if (t) text(c, HXU_DP(FIELD), HXU_DP(158), b.w - HXU_DP(FIELD + 20),
                "The board's shell, with the mouse.", FAINT);
    /* By words, on as many lines as it takes; a key is one long word. */
    const char *at = g_says;
    for (int y = 284; *at && y < CARD_H; y += 20) {
        char line[sizeof g_says];
        int  n = (int)strlen(at), all = n;
        while (n > 1 && ((n < all && at[n] != ' ') || hxu_text_measure(g_font, HXU_DP(14), at, n).width > wide)) n--;
        if (n == 1)
            for (n = all; n > 1 && hxu_text_measure(g_font, HXU_DP(14), at, n).width > wide;) n--;
        snprintf(line, sizeof line, "%.*s", n, at);
        text(c, HXU_DP(20), HXU_DP(y), wide, line, k_tones[g_tone]);
        at += n;
        while (*at == ' ') at++;
    }
}

/* ---- the pointer and the keys ---- */

static void close_menu(void) {
    if (g_open < 0) return;
    hxu_invalidate(g_combo[g_open].surface);
    g_open = g_hot = -1;
    hxu_set_flags(g_menu, HXU_HIDDEN, 0);
}

static void open_menu(int k) {
    Combo *c = &g_combo[k];
    close_menu();
    if (k != PORT && is_terminal()) return;
    if (k == PORT) look_for_ports();
    int which[ITEMS], n = rows_of(k, which);
    if (!n) return;
    g_open = k;
    g_hot = -1;
    for (int i = 0; i < n; i++) if (which[i] == picked_in(k)) g_hot = i;
    hxu_rect card = hxu_layout_rect(g_card), at = hxu_layout_rect(c->surface);
    hxu_unit x = card.x + at.x, y = card.y + at.y + at.h + HXU_DP(3);
    hxu_set_anchor(g_menu, HXU_PIN(0, 0), x, y, x + at.w, y + HXU_DP(4 + n * ROW));
    hxu_set_flags(g_menu, 0, HXU_HIDDEN);
    hxu_raise(g_menu);
    hxu_invalidate(g_menu);
    hxu_invalidate(c->surface);
}

static void pick(int k, int i) {
    int which[ITEMS], n = rows_of(k, which);
    close_menu();
    if (i < 0 || i >= n) return;
    g_combo[k].picked = which[i];
    hxu_invalidate(g_combo[k].surface);
    hxu_invalidate(g_button);
    mode_changed();
}

static void press_button(void) {
    if (g_state == OFF) connect_now();
    else if (g_state != ENDING) disconnect();
}

static int own_key(const hxu_key *k);

static int combo_events(hxu_surface *s, hxu_event *e) {
    int k = (int)((Combo *)hxu_user(s) - g_combo);
    if (e->type != HXU_EV_POINTER_DOWN) return 0;
    if (g_state != OFF) return 1;
    if (g_open == k) close_menu(); else open_menu(k);
    return 1;
}

static void pick_mode(bool terminal) {
    if (g_state != OFF) return;
    close_menu();
    if (is_slow()) g_slow_display = !terminal;
    else           g_want_terminal = terminal;
    mode_changed();
}

static int mode_events(hxu_surface *s, hxu_event *e) {
    if (e->type != HXU_EV_POINTER_DOWN) return 0;
    pick_mode(((hxu_pointer *)e->data)->x >= hxu_bounds(s).w / 2);
    return 1;
}

static int button_events(hxu_surface *s, hxu_event *e) {
    (void)s;
    if (e->type != HXU_EV_POINTER_DOWN) return 0;
    press_button();
    return 1;
}

static int card_events(hxu_surface *s, hxu_event *e) {
    (void)s;
    return e->type == HXU_EV_KEY_DOWN ? own_key(e->data) : 0;
}

static int menu_events(hxu_surface *s, hxu_event *e) {
    (void)s;
    if (e->type != HXU_EV_POINTER_DOWN && e->type != HXU_EV_POINTER_MOVE) return 0;
    int i = (int)((HXU_TO_DP(((hxu_pointer *)e->data)->y) - 2) / ROW);
    int which[ITEMS];
    if (i < 0 || g_open < 0 || i >= rows_of(g_open, which)) return 1;
    if (e->type == HXU_EV_POINTER_DOWN) pick(g_open, i);
    else if (i != g_hot) { g_hot = i; hxu_invalidate(g_menu); }
    return 1;
}

static int root_events(hxu_surface *s, hxu_event *e) {
    (void)s;
    if (e->type == HXU_EV_POINTER_DOWN && e->phase == HXU_PHASE_CAPTURE && g_open >= 0 && e->target != g_menu &&
        e->target != g_combo[g_open].surface) close_menu();
    /* A press on a list or a button takes the keys from whoever had them. */
    if (e->type == HXU_EV_POINTER_UP && e->phase == HXU_PHASE_CAPTURE)
        hxu_focus(hxu_flags(g_card) & HXU_HIDDEN ? shown_surface() : g_card);
    if (e->type == HXU_EV_CLOSE && g_state != OFF) {       /* the port is given back first */
        g_closing = true;
        if (g_state != ENDING) disconnect();
        return 1;
    }
    if (e->type == HXU_EV_WAKE) {
        uint64_t now = hxu_time_us(g_ui);
        lcd_wake(g_lcd);
        if (now >= g_next_look) {
            static unsigned frames, bytes;
            if (g_state == ON && g_terminal) {
                say(GOOD, g_kind);
            } else if (g_state == ON) {
                unsigned f = atomic_load(&g_frames), b = atomic_load(&g_bytes);
                char     line[300];
                if (f < frames) frames = bytes = 0;
                snprintf(line, sizeof line, "%s.  %u frames a second, %u KB", g_kind, f - frames, (b - bytes + 512) / 1024);
                frames = f;
                bytes = b;
                say(GOOD, line);
            } else {
                frames = bytes = 0;
                look_for_ports();
            }
            g_next_look = now + 1000000;
        }
        hxu_wake_at(g_ui, g_next_look);
    }
    return 0;
}

static void give_key(uint8_t usage, bool down) {
    if (((g_held[usage / 8] >> (usage % 8)) & 1) == down) return;
    g_held[usage / 8] ^= (uint8_t)(1u << (usage % 8));
    if (!g_unplugged) key_to_board(usage, down);
}

static void let_go(void) { for (unsigned u = 1; u < 256; u++) give_key((uint8_t)u, false); }

/* On the card, the keys are for the lists and the button. */
static int own_key(const hxu_key *k) {
    int c = g_open < 0 ? PORT : g_open;
    switch (k->key) {
    case HXU_KEY_DOWN:
    case HXU_KEY_UP: {
        if (g_state != OFF) return 1;
        if (g_open < 0) { open_menu(c); return 1; }
        int which[ITEMS], n = rows_of(c, which);
        int step = k->key == HXU_KEY_DOWN ? 1 : -1, to = g_hot < 0 && step < 0 ? n - 1 : g_hot + step;
        if (to >= 0 && to < n) g_hot = to;
        hxu_invalidate(g_menu);
        return 1;
    }
    case HXU_KEY_LEFT:   pick_mode(false); return 1;
    case HXU_KEY_RIGHT:  pick_mode(true); return 1;
    case HXU_KEY_ENTER:  if (g_open >= 0) pick(g_open, g_hot); else press_button(); return 1;
    case HXU_KEY_ESCAPE: close_menu(); return 1;
    case HXU_KEY_TAB:    if (g_open >= 0) open_menu(is_terminal() ? PORT : (g_open + 1) % COMBOS); return 1;
    default:             return 0;
    }
}

static int on_key(const hxu_key *k, bool down) {
    if (g_state != ON) return 0;
    if (k->key == HXU_KEY_F1 + 10) { if (down && !k->repeat) lcd_toggle_changed(g_lcd); return 1; }
    if (k->key == HXU_KEY_F1 + 11) {
        if (down && !k->repeat) {
            let_go();
            g_unplugged = !g_unplugged;
            g_caps = false;
            key_to_board(0, !g_unplugged);
        }
        return 1;
    }
    /* hxui has no Caps Lock key, only whether it's on. The board's own is
     * struck to agree before the key it matters to. */
    bool caps = (k->mods & HXU_MOD_CAPS) != 0;
    if (down && caps != g_caps) {
        g_caps = caps;
        give_key(INPUT_KEY_CAPS_LOCK, true);
        give_key(INPUT_KEY_CAPS_LOCK, false);
    }
    uint8_t usage = usage_of(k->key);
    /* A key let go while another window had the keyboard would stay down.
     * Any other key's event says which modifiers really are. */
    if (usage < INPUT_KEY_LEFT_CTRL) {
        if (!(k->mods & HXU_MOD_CTRL))  give_key(INPUT_KEY_LEFT_CTRL, false);
        if (!(k->mods & HXU_MOD_SHIFT)) give_key(INPUT_KEY_LEFT_SHIFT, false);
        if (!(k->mods & HXU_MOD_ALT))   give_key(INPUT_KEY_LEFT_ALT, false);
        if (!(k->mods & HXU_MOD_SUPER)) give_key(INPUT_KEY_LEFT_GUI, false);
    }
    if (usage && !k->repeat) give_key(usage, down);        /* the board repeats on its own */
    return 1;
}

/* ---- */

/* The first of them that's there; the one that the environment names goes first. */
static hxu_font *load_font(const char *variable, const char *const *paths, int count) {
    for (int i = -1; i < count; i++) {
        const char *path = i < 0 ? getenv(variable) : paths[i];
        hxu_font   *font = NULL;
        FILE       *f = path ? fopen(path, "rb") : NULL;
        if (!f) continue;
        fseek(f, 0, SEEK_END);
        long  n = ftell(f);
        void *bytes = n > 0 ? malloc((size_t)n) : NULL;    /* the font's as long as it lives */
        rewind(f);
        if (bytes && fread(bytes, 1, (size_t)n, f) == (size_t)n) font = hxu_font_new(g_ui, bytes, (size_t)n, 0);
        fclose(f);
        if (font) return font;
        free(bytes);
    }
    return NULL;
}

static bool load_fonts(void) {
    static const char *const k_text[] = {
        "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf", "/usr/share/fonts/TTF/DejaVuSans.ttf",
        "/usr/share/fonts/dejavu/DejaVuSans.ttf", "/usr/share/fonts/dejavu-sans-fonts/DejaVuSans.ttf",
        "/usr/share/fonts/truetype/noto/NotoSans-Regular.ttf", "/usr/share/fonts/noto/NotoSans-Regular.ttf",
        "/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf", "/usr/share/fonts/truetype/ubuntu/Ubuntu-R.ttf",
        "C:/Windows/Fonts/segoeui.ttf", "C:/Windows/Fonts/arial.ttf", "C:/Windows/Fonts/tahoma.ttf",
    };
    static const char *const k_mono[] = {
        "/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf", "/usr/share/fonts/TTF/DejaVuSansMono.ttf",
        "/usr/share/fonts/dejavu/DejaVuSansMono.ttf", "/usr/share/fonts/dejavu-sans-mono-fonts/DejaVuSansMono.ttf",
        "/usr/share/fonts/truetype/noto/NotoSansMono-Regular.ttf", "/usr/share/fonts/noto/NotoSansMono-Regular.ttf",
        "/usr/share/fonts/truetype/liberation/LiberationMono-Regular.ttf", "/usr/share/fonts/truetype/ubuntu/UbuntuMono-R.ttf",
        "C:/Windows/Fonts/consola.ttf", "C:/Windows/Fonts/cour.ttf", "C:/Windows/Fonts/lucon.ttf",
    };
    g_font = load_font("MGCONSOLE_FONT", k_text, (int)(sizeof k_text / sizeof k_text[0]));
    g_mono = load_font("MGCONSOLE_MONO", k_mono, (int)(sizeof k_mono / sizeof k_mono[0]));
    return g_font && g_mono;
}

static bool shot(const char *path) {
    int w, h;
    hxu_size_px(g_ui, &w, &h);
    uint32_t *px = malloc((size_t)w * (size_t)h * 4u);
    FILE     *f = px && hxu_screenshot(g_ui, px) == 0 ? fopen(path, "wb") : NULL;
    if (f) {
        fprintf(f, "P6\n%d %d\n255\n", w, h);
        for (size_t i = 0; i < (size_t)w * (size_t)h; i++)
            fwrite((uint8_t[3]){ (uint8_t)(px[i] >> 16), (uint8_t)(px[i] >> 8), (uint8_t)px[i] }, 1, 3, f);
    }
    free(px);
    return f && fclose(f) == 0;
}

static void usage(void) {
    fputs("usage: mgconsole [options] [program]\n"
          "  A board's LCD and keyboard in this window, over its USB serial port. Pick\n"
          "  the port and press Open; the board says what LCD it has. Or:\n"
          "  --port=PORT    /dev/ttyACM1, COM5...: connects to it at once\n"
          "  --terminal     a text terminal, with the mouse, instead of a screen. What a slow\n"
          "                 port starts as, unless a screen is asked for here\n"
          "  --connect      connects at once to the port it would pick, a board's first\n"
          "  --secure       only if it's encrypted, which it is once the board has paired\n"
          "  --size=WxH     another screen than the board's own; black and white, or\n"
          "  --color        in colour, or\n"
          "  --grey=BITS    in shades of grey, 1 to 8 bits of them\n"
          "  --lcd=CxR      a character LCD of C columns and R rows, such as 16x2, with 8\n"
          "                 characters that programs can draw; --lcd=CxR,N for N of them\n"
          "  --no-dots      no gap between the dots\n"
          "  --uk           a UK keyboard; otherwise US\n"
          "  --type=TEXT    types this on the board; \\n is Enter, \\t Tab, \\e Escape,\n"
          "                 \\b Backspace, \\u \\d \\l \\r the arrows\n"
          "  --seconds=N    stops after this long, --shot=FILE with a picture (PPM)\n"
          "  --replay=FILE  hxui's replay script, for the tests\n"
          "  program: what to run: menu, panel, demo, keys, lcd, shell, snake, or any in /host\n"
          "  In the window: F11 outlines what changes, F12 unplugs the keyboard.\n"
          "  mgport lists the ports, and says whether one is fast.\n", stderr);
}

/* One more in a list, or the one that's there already. */
static int add_program(const char *name) {
    Combo *c = &g_combo[PROGRAM];
    for (int i = 0; i < c->count; i++) if (!strcmp(g_programs[i], name)) return i;
    g_programs[c->count] = name;
    return c->count++;
}

static int add_screen(unsigned w, unsigned h, uint8_t format, unsigned grey) {
    static char name[60];
    Combo *c = &g_combo[SCREEN];
    Screen k = { name, (uint16_t)w, (uint16_t)h, format, (uint8_t)grey };
    for (int i = 0; i < c->count; i++)
        if (g_screens[i].width == k.width && g_screens[i].height == k.height && g_screens[i].format == k.format &&
            g_screens[i].grey == k.grey) return i;
    if (format == LINK_TEXT) snprintf(name, sizeof name, "%u x %u characters, %u to draw", w, h, grey);
    else if (grey)           snprintf(name, sizeof name, "%u x %u, %u greys", w, h, 1u << grey);
    else                     snprintf(name, sizeof name, "%u x %u, %s", w, h, format == GFX_8BIT ? "colour" : "black and white");
    g_screens[c->count] = k;
    return c->count++;
}

int main(int argc, char **argv) {
    const char *port = NULL, *picture = NULL, *script = NULL, *program = NULL;
    unsigned    width = 0, height = 0, grey = 0, seconds = 0, cols = 0, rows = 0, glyphs = 8;
    bool        color = false, at_once = false, terminal = false;
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (sscanf(a, "--size=%ux%u", &width, &height) == 2) continue;
        if (sscanf(a, "--lcd=%ux%u,%u", &cols, &rows, &glyphs) >= 2) continue;
        if (sscanf(a, "--seconds=%u", &seconds) == 1) continue;
        if (sscanf(a, "--grey=%u", &grey) == 1 && grey >= 1 && grey <= 8) continue;
        if (!strcmp(a, "--color"))       { color = true; continue; }
        if (!strcmp(a, "--no-dots"))     { g_dots = false; continue; }
        if (!strcmp(a, "--terminal"))    { terminal = true; continue; }
        if (!strcmp(a, "--secure"))      { g_secure_only = true; continue; }
        if (!strcmp(a, "--connect"))     { at_once = true; continue; }
        if (!strcmp(a, "--uk"))          { g_layout = &input_layout_uk; continue; }
        if (!strncmp(a, "--port=", 7))   { port = a + 7; at_once = true; continue; }
        if (!strncmp(a, "--type=", 7))   { g_type = a + 7; continue; }
        if (!strncmp(a, "--shot=", 7))   { picture = a + 7; continue; }
        if (!strncmp(a, "--replay=", 9)) { script = a + 9; continue; }
        if (a[0] == '-') { usage(); return 2; }
        program = a;
    }
    if (program) g_combo[PROGRAM].picked = add_program(program);
    if (cols || rows) {
        if (!cols || !rows || cols > TEXT_LCD_COLS || cols * rows > TEXT_LCD_CELLS || glyphs > TEXT_LCD_GLYPHS) {
            fprintf(stderr, "mgconsole: no character LCD of %ux%u: 1x1 to 80x4, with up to 16 characters to draw\n", cols, rows);
            return 2;
        }
        g_combo[SCREEN].picked = add_screen(cols, rows, LINK_TEXT, glyphs);
    } else if (width || color || grey) {
        if (!width) { width = 320; height = 240; }
        if (width < 16 || height < 16 || width > 2048 || height > 2048 || (width + 31) / 32 * 32 * height > MOST) {
            fprintf(stderr, "mgconsole: no screen of %ux%u\n", width, height);
            return 2;
        }
        g_combo[SCREEN].picked = add_screen(width, height, color || grey ? GFX_8BIT : GFX_1BIT, grey);
    }

    g_want_terminal = terminal;
    g_by_switch = at_once && !terminal && (cols || width || color || grey || program);
    g_slow_display = g_by_switch;

    /* 96 dpi: a unit is a pixel, so the dots come out even. */
    g_ui = hxu_open(&(hxu_desc){ .title = "mgConsole", .width = HXU_DP(1000), .height = HXU_DP(736 + STATUS),
                                 .background = HXU_RGB(28, 28, 32), .dpi = 96.0f });
    if (!g_ui) { fputs("mgconsole: no window: is there a display?\n", stderr); return 1; }
    if (!load_fonts()) { fputs("mgconsole: no font found: MGCONSOLE_FONT and MGCONSOLE_MONO can name a .ttf each\n", stderr); return 1; }
    hxu_surface *root = hxu_root(g_ui);
    hxu_set_handler(root, root_events);
    g_lcd = lcd_new(root, HXU_STRETCH, 0, 0, 0, HXU_DP(-STATUS), on_key, let_go);
    g_console = g_mono ? console_new(root, HXU_STRETCH, 0, 0, 0, HXU_DP(-STATUS), g_mono) : NULL;
    g_card = hxu_surface_new(root, &(hxu_surface_desc){
        .name = "card", .anchor = HXU_PIN(0.5, 0.4), .l = HXU_DP(-CARD_W / 2), .t = HXU_DP(-CARD_H / 2), .r = HXU_DP(CARD_W / 2),
        .b = HXU_DP(CARD_H / 2), .flags = HXU_FOCUSABLE, .draw = draw_card, .on = card_events });
    for (int i = 0; i < COMBOS; i++) {
        Combo *c = &g_combo[i];
        c->surface = hxu_surface_new(g_card, &(hxu_surface_desc){
            .name = c->name, .anchor = HXU_PIN(0, 0), .l = HXU_DP(FIELD), .t = HXU_DP(c->y),
            .r = HXU_DP(CARD_W - 20), .b = HXU_DP(c->y + 30), .draw = draw_combo, .on = combo_events, .user = c });
    }
    g_mode = hxu_surface_new(g_card, &(hxu_surface_desc){
        .name = "mode", .anchor = HXU_PIN(0, 0), .l = HXU_DP(FIELD), .t = HXU_DP(MODE_Y), .r = HXU_DP(FIELD + 220), .b = HXU_DP(MODE_Y + 30),
        .draw = draw_mode, .on = mode_events });
    g_button = hxu_surface_new(g_card, &(hxu_surface_desc){
        .name = "open", .anchor = HXU_PIN(0, 0), .l = HXU_DP(CARD_W - 140), .t = HXU_DP(226), .r = HXU_DP(CARD_W - 20), .b = HXU_DP(256),
        .draw = draw_button, .on = button_events });
    g_status = hxu_surface_new(root, &(hxu_surface_desc){
        .name = "status", .anchor = HXU_STRETCH_H(1), .t = HXU_DP(-STATUS), .draw = draw_status, .flags = HXU_PASS });
    g_leave = hxu_surface_new(root, &(hxu_surface_desc){
        .name = "leave", .anchor = HXU_PIN(1, 1), .l = HXU_DP(-130), .t = HXU_DP(-32), .r = HXU_DP(-10), .b = HXU_DP(-2),
        .draw = draw_button, .on = button_events });
    g_menu = hxu_surface_new(root, &(hxu_surface_desc){
        .name = "list", .anchor = HXU_PIN(0, 0), .flags = HXU_HIDDEN, .draw = draw_menu, .on = menu_events });
    if (!g_lcd || !g_console || !g_card || !g_mode || !g_leave || !g_button || !g_status || !g_menu) { fputs("mgconsole: no memory\n", stderr); return 1; }
    say(PLAIN, "Pick a port and press Open.");
    state(OFF);

    look_for_ports();
    if (port) {
        int at = -1;
        for (int i = 0; i < g_combo[PORT].count; i++) if (!strcmp(g_ports[i].path, port)) at = i;
        if (at < 0) {
            g_given.interface = -1;
            snprintf(g_given.path, sizeof g_given.path, "%s", port);
            look_for_ports();
            at = g_combo[PORT].count - 1;
        }
        g_combo[PORT].picked = at;
    }
    if (at_once) connect_now();
    hxu_wake_at(g_ui, g_next_look = hxu_time_us(g_ui) + 1000000);

    if (script) {
        static char text_[16384];
        FILE *f = fopen(script, "rb");
        if (f) { text_[fread(text_, 1, sizeof text_ - 1, f)] = 0; fclose(f); }
        if (!f || hxu_replay_ex(g_ui, text_, HXU_REPLAY_REALTIME) != 0) { fprintf(stderr, "mgconsole: %s: no script\n", script); return 2; }
    }
    host_platform_install_stop_handler();
    uint32_t start = host_platform_monotonic_ms(NULL);
    bool     over = false;
    unsigned frames = 0;
    while (hxu_step(g_ui, !seconds)) {
        frames = atomic_load(&g_frames);
        if (seconds) host_platform_sleep_ms(1);
        if (over || !((seconds && host_platform_monotonic_ms(NULL) - start >= seconds * 1000u) || host_platform_stop_requested())) continue;
        over = true;
        if (picture && !shot(picture)) fprintf(stderr, "mgconsole: can't write %s\n", picture);
        printf("%s\n%u frames\n", g_says, frames);
        if (g_state == OFF) break;
        g_closing = true;
        if (g_state != ENDING) disconnect();
    }
    if (g_state != OFF) { atomic_store(&g_stop, true); pthread_join(g_thread, NULL); }
    lcd_free(g_lcd);
    console_free(g_console);
    hxu_close(g_ui);
    return seconds ? g_result : 0;
}
