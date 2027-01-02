/* ============================================================
 *  ask.h — what kind of port is this? For any program that needs a fast
 *  one: a board's own USB port and a UART behind a USB adapter look alike
 *  to the PC, so it asks the board (gfx/display_link.h, LINK_QUERY). The
 *  board answers whatever is running there, which goes on and doesn't see it.
 *
 *  It sends 15 bytes: ask only on a port that the user picked, as
 *  something that isn't a Microgarbage board would take them for its own.
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#ifndef MGCONSOLE_ASK_H
#define MGCONSOLE_ASK_H

#include "serial.h"
#include "gfx/display_link.h"

typedef enum {
    ASK_OK = 0,
    ASK_SILENT,                    /* no answer: no Microgarbage board, or older firmware */
    ASK_GONE                       /* the port closed, or *stop */
} AskResult;

/* What else came meanwhile: a shell's greeting, for a terminal to show. What
 * doesn't fit is lost. */
typedef struct { uint8_t bytes[4096]; size_t count; } Early;

/* Asks up to three times, for a second and a half. stop: gives up once
 * true. It and early: NULL if not wanted. */
AskResult port_ask(Serial *s, LinkPort *out, bool (*stop)(void), Early *early);

/* The answer in words, for a person: "usb2 on the Nucleo-H745ZI-Q: fast (USB),
 * 12 Mbit/s". */
void port_describe(const LinkPort *port, char *out, size_t size);

#endif /* MGCONSOLE_ASK_H */
