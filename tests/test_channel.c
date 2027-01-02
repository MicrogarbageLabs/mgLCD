#define _GNU_SOURCE
/* The secure channel over a real stream: a pretend board on a pty, which
 * pairs, knows who it paired with, and sends back what it's sent. And the
 * files the keys are in. */
#include "hxtests.h"
#include "ask.h"
#include "channel.h"
#include "keys.h"

#include <string.h>

HXTEST(a_key_as_text) {
    uint8_t k[32], back[32];
    char    t[65];
    for (int i = 0; i < 32; i++) k[i] = (uint8_t)(i * 9);
    keys_to_text(k, t);
    HXCHECK(strlen(t) == 64 && keys_from_text(t, back) && memcmp(k, back, 32) == 0);
    t[63] = 'g';
    HXCHECK(!keys_from_text(t, back) && !keys_from_text("12", back));
}

#ifndef _WIN32
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <termios.h>
#include <unistd.h>

#include "vm/host_platform.h"

typedef struct {
    int fd;
    SecKey key;
    SecPeer known;
    bool has, pairing, plain;
    volatile int stop, break_it;
    SecLink link;
} Board;

static size_t room(void *c) { (void)c; return 4096; }
static void send(void *c, const uint8_t *d, size_t n) {
    Board  *b = c;
    uint8_t copy[1024];
    memcpy(copy, d, n);
    if (b->break_it && d[5] == 6) copy[n - 1] ^= 1;
    if (write(b->fd, copy, n) != (ssize_t)n) b->stop = 1;
}
static bool knows(void *c, SecPeer *p) { Board *b = c; return b->has && sec_same(b->known.public_key, p->public_key); }
static bool pairing(void *c) { return ((Board *)c)->pairing; }
static bool pair(void *c, const SecPeer *p) { Board *b = c; b->known = *p; b->has = true; b->pairing = false; return true; }

static void *board(void *arg) {
    Board *b = arg;
    while (!b->stop) {
        struct pollfd p = { .fd = b->fd, .events = POLLIN };
        uint8_t in[256], data[600], packet[LINK_PORT_BYTES];
        ssize_t n = poll(&p, 1, 5) > 0 && (p.revents & POLLIN) ? read(b->fd, in, sizeof in) : 0;
        uint32_t now = host_platform_monotonic_ms(NULL);
        for (ssize_t i = 0; i < n; i++) {
            const LinkReader *r = sec_take(&b->link, in[i], now);
            if (r && r->type == LINK_QUERY) {
                LinkPort port = { .fast = true, .screen = true, .secure = !b->plain, .pairing = b->pairing, .name = "usb1", .board = "Pretend" };
                sec_key_id(b->key.public_key, port.key_id);
                send(b, packet, link_port(packet, &port));
            }
            size_t got = sec_read(&b->link, data, sizeof data);
            if (got) (void)sec_write(&b->link, data, got);
        }
        sec_poll(&b->link, now);
    }
    sec_close(&b->link);
    return NULL;
}

typedef struct { Board b; pthread_t t; char path[64]; } Setup;

static void begin(Setup *s) {
    SecConfig cfg = { .me = &s->b.key, .room = room, .write = send, .knows = knows, .pairing = pairing, .pair = pair, .ctx = &s->b };
    SecKey    mine;
    HXREQUIRE(keys_mine(&mine));           /* and the random numbers */
    if (!s->b.key.secret[0]) HXREQUIRE(sec_key_make(&s->b.key));
    s->b.fd = posix_openpt(O_RDWR | O_NOCTTY);
    HXREQUIRE(s->b.fd >= 0 && grantpt(s->b.fd) == 0 && unlockpt(s->b.fd) == 0);
    snprintf(s->path, sizeof s->path, "%s", ptsname(s->b.fd));
    sec_listen(&s->b.link, &cfg);
    s->b.stop = 0;
}

/* As a program does: open, ask, and then the channel. */
static const char *go(Setup *s, Channel *c, bool pair_only, Serial **port) {
    LinkPort p;
    *port = serial_open(s->path);
    HXREQUIRE(*port != NULL);
    HXREQUIRE(pthread_create(&s->t, NULL, board, &s->b) == 0);
    HXREQUIRE_EQ_INT(ASK_OK, port_ask(*port, &p, NULL, NULL));
    return channel_open(c, *port, &p, pair_only, NULL);
}
static void finish(Setup *s, Channel *c, Serial *port) {
    channel_close(c);
    usleep(50000);
    s->b.stop = 1;
    pthread_join(s->t, NULL);
    serial_close(port);
    close(s->b.fd);
}

static void home(void) {
    static char dir[64];
    strcpy(dir, "/tmp/mgconsole-test-XXXXXX");
    HXREQUIRE(mkdtemp(dir) != NULL);
    setenv("MGCONSOLE_KEYS", dir, 1);
}

static void echo(Channel *c) {
    static uint8_t out[20000], in[20000];
    size_t got = 0;
    for (size_t i = 0; i < sizeof out; i++) out[i] = (uint8_t)(i * 31 + (i >> 7));
    for (size_t at = 0; at < sizeof out; at += 500) {      /* a pty holds 4 KB */
        HXREQUIRE(channel_write(c, out + at, 500));
        uint32_t start = host_platform_monotonic_ms(NULL);
        while (got < at + 500 && host_platform_monotonic_ms(NULL) - start < 3000) {
            int n = channel_read(c, in + got, sizeof in - got);
            HXREQUIRE(n >= 0);
            got += (size_t)n;
        }
    }
    HXCHECK(got == sizeof out && memcmp(out, in, got) == 0);
}

HXTEST(pairing_then_connecting_then_strangers) {
    static Setup   s;
    static Channel c;
    Serial *port;
    home();
    s.b.pairing = true;
    begin(&s);
    HXREQUIRE(go(&s, &c, false, &port) == NULL);
    HXCHECK(c.secure && c.paired && s.b.has);
    echo(&c);
    finish(&s, &c, port);

    begin(&s);
    HXREQUIRE(go(&s, &c, false, &port) == NULL);
    HXCHECK(c.secure && !c.paired && strcmp(c.link.peer.name, "Pretend") == 0);
    echo(&c);
    finish(&s, &c, port);

    char mine[200];
    snprintf(mine, sizeof mine, "%s", getenv("MGCONSOLE_KEYS"));
    home();                                /* another computer */
    begin(&s);
    const char *why = go(&s, &c, false, &port);
    HXCHECK(why && strstr(why, "secure add "));
    finish(&s, &c, port);

    setenv("MGCONSOLE_KEYS", mine, 1);         /* the first, which it's forgotten */
    s.b.has = false;
    begin(&s);
    why = go(&s, &c, false, &port);
    HXCHECK(why && strstr(why, "didn't let this computer in"));
    finish(&s, &c, port);

    s.b.plain = true;                      /* and what says it's open now isn't believed */
    begin(&s);
    why = go(&s, &c, false, &port);
    HXCHECK(why && strstr(why, "pretending"));
    finish(&s, &c, port);
}

HXTEST(what_was_changed_on_the_way_ends_it) {
    static Setup   s;
    static Channel c;
    Serial *port;
    char    b[8];
    int     n = 0;
    home();
    s.b.pairing = true;
    begin(&s);
    HXREQUIRE(go(&s, &c, false, &port) == NULL);
    s.b.break_it = 1;
    HXREQUIRE(channel_write(&c, "x", 1));
    for (int i = 0; i < 1000 && n == 0; i++) n = channel_read(&c, b, sizeof b);
    HXCHECK(n < 0 && strstr(channel_why(&c), "lost or changed"));
    finish(&s, &c, port);
}

HXTEST(the_files) {
    SecKey  a, b;
    SecPeer one = { .name = "one" }, two = { .name = "two words" }, all[4], got;
    uint8_t id[SEC_ID];
    char    path[200];
    struct stat st;
    home();
    HXREQUIRE(keys_mine(&a) && keys_mine(&b) && memcmp(&a, &b, sizeof a) == 0);
    snprintf(path, sizeof path, "%s/key", getenv("MGCONSOLE_KEYS"));
    HXREQUIRE(stat(path, &st) == 0 && (st.st_mode & 0777) == 0600);
    memset(one.public_key, 1, 32);
    memset(two.public_key, 2, 32);
    HXREQUIRE(keys_add_board(&one) && keys_add_board(&two) && keys_add_board(&one) && keys_boards(all, 4) == 2);
    sec_key_id(two.public_key, id);
    HXCHECK(keys_board(id, &got) && strcmp(got.name, "two words") == 0);
    HXCHECK(keys_forget_board(id) && !keys_board(id, &got) && keys_boards(all, 4) == 1);
    FILE *f = fopen(path, "w");
    fputs("nonsense\n", f);
    fclose(f);
    HXCHECK(!keys_mine(&a) && strstr(keys_error(), "isn't a key"));     /* and it isn't replaced */
}
#endif
