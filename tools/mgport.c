/* mgport — which serial ports there are, and whether one is fast.
 *
 *   mgport           lists them. Opens none
 *   mgport PORT      asks the board on it: 0 if it's fast, 1 if it's slow,
 *                    2 if nothing answered, 3 if it can't be opened
 *
 * For scripts, and programs that would rather run this than use ask.h.
 * Public domain (CC0). No warranty. */

#include "ask.h"

#include <stdio.h>

int main(int argc, char **argv) {
    if (argc > 2 || (argc == 2 && argv[1][0] == '-')) {
        fputs("usage: mgport [PORT]\n  No PORT: lists the serial ports. With one, asks it what it is:\n"
              "  0 fast, 1 slow, 2 no answer, 3 it can't be opened.\n", stderr);
        return 3;
    }
    if (argc == 1) {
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
    Serial *s = serial_open(argv[1]);
    if (!s) { fprintf(stderr, "mgport: %s: %s\n", argv[1], serial_error()); return 3; }
    LinkPort  port;
    AskResult r = port_ask(s, &port, NULL);
    serial_close(s);
    if (r != ASK_OK) {
        printf("%s: no answer. Not a Microgarbage board, or its firmware is too old to say.\n", argv[1]);
        return 2;
    }
    char text[120];
    port_describe(&port, text, sizeof text);
    printf("%s: %s\n", argv[1], text);
    return port.fast ? 0 : 1;
}
