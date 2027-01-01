/* ============================================================
 *  ask.c — see ask.h. Public domain (CC0). No warranty.
 * ============================================================ */
#include "ask.h"

#include "vm/host_platform.h"

#include <stdio.h>

AskResult port_ask(Serial *s, LinkPort *out, bool (*stop)(void)) {
    uint8_t    query[LINK_QUERY_BYTES], in[1024];
    LinkReader reader = { 0 };
    link_query(query);
    for (int tries = 0; tries < 3; tries++) {
        uint32_t start = host_platform_monotonic_ms(NULL);
        if (!serial_write(s, query, sizeof query)) return ASK_GONE;
        while (host_platform_monotonic_ms(NULL) - start < 500) {
            if (stop && stop()) return ASK_GONE;
            int n = serial_read(s, in, sizeof in);
            if (n < 0) return ASK_GONE;
            for (int i = 0; i < n; i++)
                if (link_read(&reader, in[i]) && reader.type == LINK_PORT &&
                    link_read_port(reader.data, reader.bytes, out)) return ASK_OK;
        }
    }
    return ASK_SILENT;
}

void port_describe(const LinkPort *p, char *out, size_t size) {
    char speed[40];
    if (p->bits_per_second >= 1000000) snprintf(speed, sizeof speed, "%u Mbit/s", (unsigned)(p->bits_per_second / 1000000));
    else                               snprintf(speed, sizeof speed, "%u bits/s", (unsigned)p->bits_per_second);
    snprintf(out, size, "%s on the %s: %s, %s%s", p->name, p->board, p->fast ? "fast (USB)" : "slow (UART)", speed,
             p->screen ? ", has the screen" : "");
}
