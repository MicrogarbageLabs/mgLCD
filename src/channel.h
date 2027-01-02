/* ============================================================
 *  channel.h — a port that has said what it is (ask.h), with the secure
 *  channel on it if the board wants that (secure/secure_link.h). Read and
 *  write as on the port itself.
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#ifndef MGCONSOLE_CHANNEL_H
#define MGCONSOLE_CHANNEL_H

#include "serial.h"
#include "secure/secure_link.h"

typedef struct {
    Serial *port;
    bool    secure;                /* else anyone on the way can read it */
    bool    paired;                /* with this connection */
    SecKey  me;
    SecLink link;
    bool    gone;                  /* the port didn't take something */
    uint8_t in[4096];
    int     at, bytes;
    char    why[400];
} Channel;

/* NULL: it's open. Or why not, for a person. A board that lets a computer pair
 * now is paired with, which closes it to everyone else. pair_only: nothing but
 * that. stop: gives up once true; NULL if not wanted. */
const char *channel_open(Channel *c, Serial *s, const LinkPort *port, bool pair_only, bool (*stop)(void));

/* As serial_read and serial_write. -1 or false: channel_why. */
int  channel_read(Channel *c, void *buf, size_t max);
bool channel_write(Channel *c, const void *data, size_t bytes);
const char *channel_why(const Channel *c);
/* On an open board: the screen isn't wanted any more. A UART can't tell that
 * from its port being closed; the end of a session does. */
void channel_goodbye(Channel *c);
/* Ends the session. The port is still the caller's to close. */
void channel_close(Channel *c);

#endif /* MGCONSOLE_CHANNEL_H */
