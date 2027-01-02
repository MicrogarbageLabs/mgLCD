#define _GNU_SOURCE
/* Asking a port what it is, with a pretend board on a pty. */
#include "hxtests.h"
#include "ask.h"

#include <string.h>

HXTEST(an_answer_in_words) {
    char     text[120];
    LinkPort p = { .fast = true, .screen = true, .bits_per_second = 12000000, .name = "usb1", .board = "Nucleo" };
    port_describe(&p, text, sizeof text);
    HXCHECK(strcmp("usb1 on the Nucleo: fast (USB), 12 Mbit/s, can be a screen", text) == 0);
    p = (LinkPort){ .bits_per_second = 115200, .name = "uart", .board = "Nucleo" };
    port_describe(&p, text, sizeof text);
    HXCHECK(strcmp("uart on the Nucleo: slow (UART), 115200 bits/s", text) == 0);
}

#ifndef _WIN32
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdlib.h>
#include <termios.h>
#include <unistd.h>

typedef struct { int fd, deaf; volatile int stop, queries; } Board;    /* deaf: to that many queries */

/* A shell that's printing all the while, on a board that answers. */
static void *board(void *arg) {
    Board       *b = arg;
    LinkListener l = { 0 };
    LinkHello    h;
    while (!b->stop) {
        uint8_t in[64], out[LINK_HELLO_BYTES], packet[LINK_PORT_BYTES];
        struct pollfd p = { .fd = b->fd, .events = POLLIN };
        if (write(b->fd, "\x1b[1m/td0 $ \xFF", 12) < 0) break;
        if (poll(&p, 1, 20) <= 0) continue;
        ssize_t n = read(b->fd, in, sizeof in);
        for (ssize_t i = 0; i < n; i++) {
            LinkHeard heard;
            link_listen(&l, in[i], out, &h, &heard);
            if (heard != LINK_HEARD_QUERY || ++b->queries <= b->deaf) continue;
            LinkPort port = { .bits_per_second = 115200, .name = "uart", .board = "Nucleo" };
            if (write(b->fd, packet, link_port(packet, &port)) < 0) break;
        }
    }
    return NULL;
}

static AskResult ask(int deaf, LinkPort *port, int *queries) {
    Board     b = { .fd = posix_openpt(O_RDWR | O_NOCTTY), .deaf = deaf };
    pthread_t t;
    HXREQUIRE(b.fd >= 0 && grantpt(b.fd) == 0 && unlockpt(b.fd) == 0);
    Serial *s = serial_open(ptsname(b.fd));
    HXREQUIRE(s != NULL);
    HXREQUIRE(pthread_create(&t, NULL, board, &b) == 0);
    AskResult r = port_ask(s, port, NULL, NULL);
    b.stop = 1;
    pthread_join(t, NULL);
    serial_close(s);
    close(b.fd);
    *queries = b.queries;
    return r;
}

HXTEST(the_answer_is_found_in_what_a_shell_prints) {
    LinkPort p;
    int      n;
    HXREQUIRE_EQ_INT(ASK_OK, ask(0, &p, &n));
    HXCHECK(!p.fast && !p.screen && p.bits_per_second == 115200 && strcmp("uart", p.name) == 0);
    HXCHECK_EQ_INT(1, n);
}

HXTEST(a_board_that_missed_one_is_asked_again) {
    LinkPort p;
    int      n;
    HXCHECK_EQ_INT(ASK_OK, ask(1, &p, &n));
    HXCHECK_EQ_INT(2, n);
}

HXTEST(what_never_answers_is_given_up_on) {
    LinkPort p;
    int      n;
    HXCHECK_EQ_INT(ASK_SILENT, ask(99, &p, &n));
    HXCHECK_EQ_INT(3, n);
}
#endif
