#define _GNU_SOURCE
/* The list of ports: Linux's from a pretend /sys, and the IDs that Windows gives. */
#include "hxtests.h"
#include "serial.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

HXTEST(a_windows_id_is_read) {
    SerialInfo p = { .interface = 9 };
    serial_read_id("USB\\VID_1209&PID_0001&REV_0200&MI_06", &p);
    HXCHECK_EQ_INT(0x1209, p.vendor);
    HXCHECK_EQ_INT(0x0001, p.device);
    HXCHECK_EQ_INT(6, p.interface);
    serial_read_id("ACPI\\PNP0501", &p);
    HXCHECK_EQ_INT(0, p.vendor);
    HXCHECK_EQ_INT(-1, p.interface);
}

HXTEST(a_port_is_described) {
    char       text[300];
    SerialInfo p = { .path = "/dev/ttyACM1", .product = "Nucleo", .part = "Console 1" };
    serial_describe(&p, text, sizeof text);
    HXCHECK(strcmp("Nucleo, Console 1 (ttyACM1)", text) == 0);
    *p.part = 0;
    serial_describe(&p, text, sizeof text);
    HXCHECK(strcmp("Nucleo (ttyACM1)", text) == 0);
    SerialInfo com = { .path = "COM5" };
    serial_describe(&com, text, sizeof text);
    HXCHECK(strcmp("COM5", text) == 0);
}

#ifndef _WIN32
#include <unistd.h>

static char g_root[] = "/tmp/mgconsole-sys-XXXXXX";

static void run(const char *format, const char *a, const char *b) {
    char command[700];
    snprintf(command, sizeof command, "cd '%s' && ", g_root);
    size_t n = strlen(command);
    snprintf(command + n, sizeof command - n, format, a, b);
    HXREQUIRE(system(command) == 0);
}
static void put(const char *file, const char *text) { run("echo '%2$s' > '%1$s'", file, text); }

/* What's in a PC: a board with two ports, an adapter of each of the two kinds
 * that Linux has, a real UART, one that isn't there, and a console. */
HXTEST(linux_ports_are_sorted_and_phantoms_left_out) {
    SerialInfo p[16];
    HXREQUIRE(mkdtemp(g_root) != NULL);
    run("mkdir -p sys/class/tty/tty0 sys/class/tty/ttyS0 sys/class/tty/ttyS4 sys/class/tty/ttyACM0 sys/class/tty/ttyACM1 "
        "sys/class/tty/ttyACM10 sys/class/tty/ttyUSB0 usb/1-3/1-3:1.0 usb/1-3/1-3:1.2 usb/1-4/1-4:1.2 usb/1-5/1-5:1.0/ttyUSB0 pnp/0", "", "");
    put("sys/class/tty/ttyS0/type", "4");  run("ln -s ../../../../pnp/0 sys/class/tty/ttyS0/device", "", "");
    put("sys/class/tty/ttyS4/type", "0");  run("ln -s ../../../../pnp/0 sys/class/tty/ttyS4/device", "", "");
    run("ln -s ../../../../usb/1-3/1-3:1.0 sys/class/tty/ttyACM1/device", "", "");
    run("ln -s ../../../../usb/1-3/1-3:1.2 sys/class/tty/ttyACM10/device", "", "");
    run("ln -s ../../../../usb/1-4/1-4:1.2 sys/class/tty/ttyACM0/device", "", "");
    run("ln -s ../../../../usb/1-5/1-5:1.0/ttyUSB0 sys/class/tty/ttyUSB0/device", "", "");
    put("usb/1-3/idVendor", "1209"); put("usb/1-3/idProduct", "0001");
    put("usb/1-3/manufacturer", "Microgarbage OS"); put("usb/1-3/product", "A board");
    put("usb/1-3/1-3:1.0/bInterfaceNumber", "00"); put("usb/1-3/1-3:1.0/interface", "Console 1");
    put("usb/1-3/1-3:1.2/bInterfaceNumber", "02"); put("usb/1-3/1-3:1.2/interface", "Console 2");
    put("usb/1-4/idVendor", "0483"); put("usb/1-4/idProduct", "374e"); put("usb/1-4/product", "STLINK-V3");
    put("usb/1-4/1-4:1.2/bInterfaceNumber", "02");
    put("usb/1-5/idVendor", "1a86"); put("usb/1-5/idProduct", "7523"); put("usb/1-5/product", "USB Serial");
    put("usb/1-5/1-5:1.0/bInterfaceNumber", "00");

    unsigned n = serial_list_in(g_root, p, 16);
    run("rm -r sys usb pnp && rmdir '%s'", g_root, "");
    HXREQUIRE_EQ_INT(5, (int)n);
    static const char *const k_paths[] = { "/dev/ttyACM1", "/dev/ttyACM10", "/dev/ttyACM0", "/dev/ttyUSB0", "/dev/ttyS0" };
    for (unsigned i = 0; i < n; i++) HXCHECK(strcmp(k_paths[i], p[i].path) == 0);
    HXCHECK(p[0].board && p[1].board && !p[0].adapter && !p[2].board && !p[4].board);
    HXCHECK(strcmp("Console 2", p[1].part) == 0 && p[1].interface == 2 && p[1].vendor == 0x1209);
    HXCHECK(p[2].adapter && p[3].adapter && !p[4].adapter);
    HXCHECK(strcmp("USB Serial", p[3].product) == 0);
}
#endif
