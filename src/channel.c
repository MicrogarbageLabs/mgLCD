/* ============================================================
 *  channel.c — see channel.h. Public domain (CC0). No warranty.
 * ============================================================ */
#include "channel.h"
#include "keys.h"

#include "vm/host_platform.h"

#include <stdio.h>
#include <string.h>

static const char k_gone[] = "The port has gone: was the board unplugged, or reset?";

/* The system's buffer takes whatever we have. */
static size_t room(void *ctx) { (void)ctx; return 1 << 20; }
static void write_port(void *ctx, const uint8_t *data, size_t n) {
    Channel *c = ctx;
    if (!serial_write(c->port, data, n)) c->gone = true;
}

/* Takes in what came, up to data to read. False: the port has gone. */
static bool turn(Channel *c) {
    if (c->at == c->bytes) {
        int n = serial_read(c->port, c->in, sizeof c->in);
        if (n < 0) c->gone = true;
        c->at = 0;
        c->bytes = n < 0 ? 0 : n;
    }
    uint32_t now = host_platform_monotonic_ms(NULL);
    while (c->at < c->bytes && sec_wants(&c->link)) (void)sec_take(&c->link, c->in[c->at++], now);
    sec_poll(&c->link, now);
    return !c->gone;
}

const char *channel_open(Channel *c, Serial *s, const LinkPort *port, bool pair_only, bool (*stop)(void)) {
    SecConfig cfg = { .me = &c->me, .room = room, .write = write_port, .ctx = c };
    SecPeer   board;
    char      name[SEC_NAME], mine[65];
    uint32_t  now = host_platform_monotonic_ms(NULL);
    memset(c, 0, sizeof *c);
    c->port = s;
    c->secure = port->secure;
    bool known = keys_board(port->key_id, &board);
    if (!port->secure) {
        if (pair_only) return "The board isn't letting a computer pair now: press its button first (the Nucleo's blue one).";
        if (!known) return NULL;
        return "This computer paired with that board, which now says that anyone may connect, unencrypted. Either it was opened "
               "up, or something is pretending to be it. If it was opened up on purpose: mgport --forget PORT, then try again.";
    }
    if (!keys_mine(&c->me)) { snprintf(c->why, sizeof c->why, "No key: %s.", keys_error()); return c->why; }
    keys_to_text(c->me.public_key, mine);
    if (port->pairing) {
        keys_my_name(name);
        c->paired = true;
        sec_pair(&c->link, &cfg, name, now);
    } else if (pair_only) {
        snprintf(c->why, sizeof c->why, "The board has paired already. A computer that's in can add this one: secure add %s NAME", mine);
        return c->why;
    } else if (!known) {
        snprintf(c->why, sizeof c->why, "That board lets in only the computers it knows, and this isn't one. One that is can add it, "
                 "with the board's command: secure add %s NAME", mine);
        return c->why;
    } else {
        sec_connect(&c->link, &cfg, &board, now);
    }
    while (c->link.state == SEC_BUSY) {
        if (stop && stop()) { sec_close(&c->link); return "Stopped."; }
        if (!turn(c)) { sec_close(&c->link); return k_gone; }
    }
    if (c->paired && c->link.asked) {      /* even if its answer never came: it may know us now */
        board = c->link.peer;
        snprintf(board.name, sizeof board.name, "%s", port->board);
        if (!keys_add_board(&board)) {
            sec_close(&c->link);
            snprintf(c->why, sizeof c->why, "Paired, but the board's key couldn't be kept: %s.", keys_error());
            return c->why;
        }
    }
    if (c->link.state == SEC_UP) return NULL;
    if (!c->paired && c->link.why == SEC_SILENT)
        return "The board didn't let this computer in. Was it taken off the board's list?";
    snprintf(c->why, sizeof c->why, "No secure connection: %s.", sec_why(c->link.why));
    return c->why;
}

int channel_read(Channel *c, void *buf, size_t max) {
    if (!c->secure) return serial_read(c->port, buf, max);
    uint8_t *to = buf;
    size_t   n = 0;
    do {
        n += sec_read(&c->link, to + n, max - n);
        if (n == max) break;
        if (c->link.state != SEC_UP || !turn(c)) return n ? (int)n : -1;
    } while (!sec_wants(&c->link) || c->at < c->bytes);
    return (int)n;
}

bool channel_write(Channel *c, const void *data, size_t bytes) {
    if (!c->secure) return serial_write(c->port, data, bytes);
    return sec_write(&c->link, data, bytes) == bytes && !c->gone;
}

const char *channel_why(const Channel *c) {
    if (!c->secure || c->gone || c->link.state == SEC_UP) return k_gone;
    switch (c->link.why) {
    case SEC_CLOSED: return "The board ended the connection.";
    case SEC_BROKEN: return "Something on the way was lost or changed, so the connection was ended. Connect again.";
    default:         return "The board stopped answering. Was it reset?";
    }
}

void channel_close(Channel *c) { if (c->secure) sec_close(&c->link); }

void channel_goodbye(Channel *c) {
    uint8_t packet[LINK_HEADER];
    if (!c->secure) (void)serial_write(c->port, packet, link_packet(packet, LINK_BYE, "", 0));
}
