/* mgport — which serial ports there are, and whether one is fast; pairing
 * with a board; and a terminal through its secure channel.
 *
 *   mgport                  lists the ports. Opens none
 *   mgport PORT             asks the board on it: 0 if it's fast, 1 if it's
 *                           slow, 2 if nothing answered, 3 if it can't be opened
 *   mgport --terminal PORT  a terminal, encrypted if the board wants that
 *   mgport --pair PORT      pairs, while the board allows it
 *   mgport --forget PORT    forgets the board's key
 *   mgport --key            this computer's public key, for a board's secure add
 *   mgport --trust KEY NAME a board's, from someone who has paired with it
 *
 * For scripts, and programs that would rather run this than use ask.h.
 * Public domain (CC0). No warranty. */

#include "ask.h"
#include "channel.h"
#include "keys.h"

#include "vm/host_platform.h"

#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#include <fcntl.h>
#include <io.h>
#define read _read
static DWORD g_in, g_out;
static void raw(bool on) {
    HANDLE in = GetStdHandle(STD_INPUT_HANDLE), out = GetStdHandle(STD_OUTPUT_HANDLE);
    if (on) {
        _setmode(0, _O_BINARY);
        _setmode(1, _O_BINARY);
        GetConsoleMode(in, &g_in);
        GetConsoleMode(out, &g_out);
        SetConsoleMode(in, 0x0200);                     /* keys as they're typed, arrows as escapes */
        SetConsoleMode(out, 1 | 0x0004 | 0x0008);       /* and the board's escapes are obeyed */
    } else {
        SetConsoleMode(in, g_in);
        SetConsoleMode(out, g_out);
    }
}
#else
#include <termios.h>
#include <unistd.h>
static struct termios g_was;
static bool g_tty;
static void raw(bool on) {
    if (on) {
        g_tty = tcgetattr(0, &g_was) == 0;
        struct termios t = g_was;
        t.c_iflag &= ~(tcflag_t)(ICRNL | IXON | INLCR | ISTRIP);
        t.c_lflag &= ~(tcflag_t)(ICANON | ECHO | ISIG | IEXTEN);
        t.c_cc[VMIN] = 1;
        t.c_cc[VTIME] = 0;
        if (g_tty) tcsetattr(0, TCSANOW, &t);
    } else if (g_tty) {
        tcsetattr(0, TCSANOW, &g_was);
    }
}
#endif

/* What's typed, from a thread that waits for it. */
static uint8_t     g_typed[4096];
static atomic_uint g_typed_in, g_typed_out;
static atomic_bool g_typed_end;

static void *typing(void *arg) {
    unsigned char c;
    (void)arg;
    /* Not with stdio: this thread would hold stdin's lock, and exit waits for it. */
    while (read(0, &c, 1) == 1) {
        while (atomic_load(&g_typed_in) - atomic_load(&g_typed_out) == sizeof g_typed) host_platform_sleep_ms(1);
        g_typed[atomic_load(&g_typed_in) % sizeof g_typed] = c;
        atomic_fetch_add(&g_typed_in, 1);
    }
    atomic_store(&g_typed_end, true);
    return NULL;
}

/* Until Ctrl-], the board goes, or the input ends and nothing has come for a
 * second. */
static int terminal(Channel *c) {
    enum { LEAVE = 0x1D };
    pthread_t t;
    uint32_t  heard = host_platform_monotonic_ms(NULL);
    bool      leave = false, gone = false;
    raw(true);
    if (pthread_create(&t, NULL, typing, NULL) != 0) { raw(false); return 3; }
    while (!leave && !gone) {
        uint8_t  in[4096], out[256];
        unsigned n = 0;
        int      got = channel_read(c, in, sizeof in);
        uint32_t now = host_platform_monotonic_ms(NULL);
        if (got > 0) { fwrite(in, 1, (size_t)got, stdout); fflush(stdout); heard = now; }
        while (n < sizeof out && !leave && atomic_load(&g_typed_out) != atomic_load(&g_typed_in)) {
            uint8_t k = g_typed[atomic_load(&g_typed_out) % sizeof g_typed];
            atomic_fetch_add(&g_typed_out, 1);
            if (k == LEAVE) leave = true;
            else            out[n++] = k;
        }
        if (n) heard = now;
        gone = got < 0 || (n && !channel_write(c, out, n));
        if (atomic_load(&g_typed_end) && now - heard > 1000) leave = true;
    }
    raw(false);
    fputs("\n", stderr);
    if (gone) fprintf(stderr, "mgport: %s\n", channel_why(c));
    return gone ? 2 : 0;
}

static int list(void) {
    static SerialInfo ports[64];
    unsigned n = serial_list(ports, 64);
    for (unsigned i = 0; i < n; i++) {
        char text[300];
        serial_describe(&ports[i], text, sizeof text);
        printf("%-16s %s%s%s%s%s\n", ports[i].path, text,
               ports[i].board ? "  [Microgarbage]" : ports[i].adapter ? "  [UART adapter]" : "",
               *ports[i].user ? "  [in use by " : "", ports[i].user, *ports[i].user ? "]" : "");
    }
    if (!n) puts("No serial ports.");
    return 0;
}

static int usage(void) {
    fputs("usage: mgport [PORT]\n"
          "  No PORT: lists the serial ports. With one, asks it what it is:\n"
          "  0 fast, 1 slow, 2 no answer, 3 it can't be opened.\n"
          "  --terminal PORT   a terminal, encrypted once paired; Ctrl-] leaves it\n"
          "  --pair PORT       pairs with the board, after its button was pressed. From then\n"
          "                    on it lets in only this computer, and those it adds\n"
          "  --forget PORT     forgets the board's key\n"
          "  --key             this computer's public key, for the board's: secure add KEY NAME\n"
          "  --trust KEY NAME  a board's public key, if another computer paired with it\n", stderr);
    return 3;
}

int main(int argc, char **argv) {
    const char *what = argc > 1 && argv[1][0] == '-' ? argv[1] : "";
    const char *path = argc == 2 && !*what ? argv[1] : argc == 3 ? argv[2] : NULL;
    SecKey      mine;
    SecPeer     board;
    char        text[200];
    if (argc == 1) return list();
    if (!strcmp(what, "--key") && argc == 2) {
        if (!keys_mine(&mine)) { fprintf(stderr, "mgport: %s\n", keys_error()); return 3; }
        keys_to_text(mine.public_key, text);
        puts(text);
        return 0;
    }
    if (!strcmp(what, "--trust") && argc == 4) {
        memset(&board, 0, sizeof board);
        if (!keys_from_text(argv[2], board.public_key)) { fputs("mgport: a key is 64 hex digits\n", stderr); return 3; }
        snprintf(board.name, sizeof board.name, "%.*s", SEC_NAME - 1, argv[3]);
        if (!keys_add_board(&board)) { fprintf(stderr, "mgport: %s\n", keys_error()); return 3; }
        return 0;
    }
    bool pair = !strcmp(what, "--pair"), term = !strcmp(what, "--terminal"), forget = !strcmp(what, "--forget");
    if (!path || (*what && !pair && !term && !forget)) return usage();

    Serial *s = serial_open(path);
    if (!s) { fprintf(stderr, "mgport: %s: %s\n", path, serial_error()); return 3; }
    LinkPort  port;
    static Early early;
    AskResult r = port_ask(s, &port, NULL, &early);
    if (r != ASK_OK) {
        serial_close(s);
        printf("%s: no answer. Not a Microgarbage board, or its firmware is too old to say.\n", path);
        return 2;
    }
    int result = port.fast ? 0 : 1;
    if (!*what) {
        port_describe(&port, text, sizeof text);
        printf("%s: %s\n", path, text);
    } else if (forget) {
        result = keys_board(port.key_id, &board) ? (keys_forget_board(port.key_id) ? 0 : 3) : 2;
        puts(result == 0 ? "Forgotten." : result == 2 ? "This computer never paired with that board." : keys_error());
    } else {
        static Channel c;
        const char *why = channel_open(&c, s, &port, pair, NULL);
        if (why) {
            fprintf(stderr, "mgport: %s\n", why);
            result = 2;
        } else {
            if (c.paired) fprintf(stderr, "Paired with the %s: it lets in only this computer now, and those it adds.\n", port.board);
            result = 0;
            if (term) {
                fprintf(stderr, "%s on the %s, %s. Ctrl-] leaves.\n", port.name, port.board, c.secure ? "encrypted" : "NOT encrypted");
                if (!c.secure) fwrite(early.bytes, 1, early.count, stdout);
                result = terminal(&c);
            }
            channel_close(&c);
        }
    }
    serial_close(s);
    return result;
}
