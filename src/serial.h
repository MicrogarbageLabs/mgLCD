/* ============================================================
 *  serial.h — the PC's serial ports: which there are, and bytes through
 *  one. Linux and Windows. Public domain (CC0). No warranty.
 * ============================================================ */
#ifndef MGCONSOLE_SERIAL_H
#define MGCONSOLE_SERIAL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* ---- which there are ---- */

/* What the system knows of a port without opening it. Opening one isn't
 * harmless: it resets an Arduino, and starts a shell on a Microgarbage board. */
typedef struct {
    char     path[128];            /* to open it: "/dev/ttyACM0", "COM5" */
    char     product[96];          /* what's plugged in, "" if it doesn't say */
    char     part[64];             /* which of its ports this is: "Console 1" */
    char     user[32];             /* the program that has it open, if that can be seen (Linux) */
    uint16_t vendor, device;       /* USB's IDs; 0: not on USB */
    int      interface;            /* the USB interface, for the order; or -1 */
    bool     board;                /* it says it's a Microgarbage board */
    bool     adapter;              /* a USB adapter with a UART behind it, by its maker's ID */
} SerialInfo;

/* Fills out with up to max, the boards' first, and returns how many. Ports
 * that Linux names though there's nothing there (ttyS4...) are left out. */
unsigned serial_list(SerialInfo *out, unsigned max);

/* One line for a list: "Nucleo-H745ZI-Q console, Console 1 (ttyACM1)". */
void serial_describe(const SerialInfo *port, char *out, size_t size);

/* For the tests: the list from another root than / (Linux), and a Windows
 * hardware ID, "USB\VID_1209&PID_0001&MI_02". */
unsigned serial_list_in(const char *root, SerialInfo *out, unsigned max);
void     serial_read_id(const char *id, SerialInfo *port);

/* ---- bytes ---- */

typedef struct Serial Serial;

/* NULL: serial_error says why. 115200, 8 bits, which USB takes no notice of. */
Serial     *serial_open(const char *path);
const char *serial_error(void);
/* What has come, after waiting 2 ms at most for some: 0 if none, -1 if the
 * port has gone. */
int  serial_read(Serial *s, void *buf, size_t max);
bool serial_write(Serial *s, const void *data, size_t bytes);
void serial_close(Serial *s);

#endif /* MGCONSOLE_SERIAL_H */
