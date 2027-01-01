/* ============================================================
 *  serial.c — see serial.h. Public domain (CC0). No warranty.
 * ============================================================ */

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <setupapi.h>
#else
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>
#endif

#include "serial.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static char g_error[200];
const char *serial_error(void) { return g_error; }

/* ---- what both systems' lists share ---- */

static void set(char *to, size_t size, const char *from) { snprintf(to, size, "%s", from); }

static void judge(SerialInfo *p, const char *maker) {
    /* ST-LINK, FTDI, Silicon Labs, WCH, Prolific: a UART behind each. */
    p->adapter = (p->vendor == 0x0483 && (p->device & 0xFFF0) == 0x3740 && p->device != 0x3740) ||
                 (p->vendor == 0x0483 && (p->device & 0xFFF0) == 0x3750) ||
                 p->vendor == 0x0403 || p->vendor == 0x10C4 || p->vendor == 0x1A86 || p->vendor == 0x067B;
    p->board = !strcmp(maker, "Microgarbage OS");
}

static int rank(const SerialInfo *p) { return p->board ? 0 : p->vendor ? 1 : 2; }

static int in_order(const void *a, const void *b) {
    const SerialInfo *p = a, *q = b;
    if (rank(p) != rank(q)) return rank(p) - rank(q);
    int by_product = strcmp(p->product, q->product);
    if (by_product) return by_product;
    size_t m = strlen(p->path), n = strlen(q->path);
    /* Two boards alike: each one's ports stay together as the system numbers them. */
    if (m != n) return m < n ? -1 : 1;     /* COM9 before COM10 */
    return strcmp(p->path, q->path);
}

void serial_describe(const SerialInfo *p, char *out, size_t size) {
    const char *name = strrchr(p->path, '/');
    name = name ? name + 1 : p->path;
    if (!*p->product)   snprintf(out, size, "%s", name);
    else if (!*p->part) snprintf(out, size, "%s (%s)", p->product, name);
    else                snprintf(out, size, "%s, %s (%s)", p->product, p->part, name);
}

void serial_read_id(const char *id, SerialInfo *p) {
    const char *v = strstr(id, "VID_"), *d = strstr(id, "PID_"), *i = strstr(id, "MI_");
    p->vendor = v ? (uint16_t)strtoul(v + 4, NULL, 16) : 0;
    p->device = d ? (uint16_t)strtoul(d + 4, NULL, 16) : 0;
    p->interface = i ? (int)strtoul(i + 3, NULL, 16) : -1;
}

#ifdef _WIN32

/* ---- which there are ---- */

unsigned serial_list_in(const char *root, SerialInfo *out, unsigned max) { (void)root; (void)out; (void)max; return 0; }

/* The device class "Ports (COM & LPT)", and the names that the device itself
 * gives over USB (Windows 7 and later). Written out: MinGW has no library of them. */
static const GUID k_ports = { 0x4D36E978, 0xE325, 0x11CE, { 0xBF, 0xC1, 0x08, 0x00, 0x2B, 0xE1, 0x03, 0x18 } };
typedef struct { GUID group; DWORD id; } PropertyKey;
static const PropertyKey k_reported = {
    { 0x540B947E, 0x8B40, 0x45BC, { 0xA8, 0xA2, 0x6A, 0x0B, 0x89, 0x4C, 0xBD, 0xA2 } }, 4 };
typedef BOOL (WINAPI *GetProperty)(HDEVINFO, PSP_DEVINFO_DATA, const PropertyKey *, ULONG *, PBYTE, DWORD, PDWORD, DWORD);

/* What a device calls itself over USB. */
static void reported(GetProperty get, HDEVINFO set_, SP_DEVINFO_DATA *dev, char *out, size_t size) {
    WCHAR wide[128] = { 0 };
    ULONG type = 0;
    *out = 0;
    if (get && get(set_, dev, &k_reported, &type, (PBYTE)wide, sizeof wide - sizeof *wide, NULL, 0))
        WideCharToMultiByte(CP_UTF8, 0, wide, -1, out, (int)size, NULL, NULL);
    out[size - 1] = 0;
}

typedef DWORD (WINAPI *GetParent_)(DWORD *, DWORD, ULONG);
typedef DWORD (WINAPI *GetId)(DWORD, char *, ULONG, ULONG);

/* What the device that a port is part of calls itself. */
static void reported_parent(GetProperty get, DWORD port, char *out, size_t size) {
    static GetParent_ parent;
    static GetId      id_of;
    char  id[256];
    DWORD up;
    SP_DEVINFO_DATA dev = { .cbSize = sizeof dev };
    *out = 0;
    if (!parent) {
        HMODULE m = LoadLibraryA("cfgmgr32.dll");
        if (!m) return;
        parent = (GetParent_)(void (*)(void))GetProcAddress(m, "CM_Get_Parent");
        id_of = (GetId)(void (*)(void))GetProcAddress(m, "CM_Get_Device_IDA");
    }
    if (!parent || !id_of || parent(&up, port, 0) != 0 || id_of(up, id, sizeof id, 0) != 0) return;
    HDEVINFO one = SetupDiCreateDeviceInfoList(NULL, NULL);
    if (one == INVALID_HANDLE_VALUE) return;
    if (SetupDiOpenDeviceInfoA(one, id, NULL, 0, &dev)) reported(get, one, &dev, out, size);
    SetupDiDestroyDeviceInfoList(one);
}

unsigned serial_list(SerialInfo *out, unsigned max) {
    unsigned n = 0;
    SP_DEVINFO_DATA dev = { .cbSize = sizeof dev };
    HMODULE     lib = GetModuleHandleA("setupapi.dll");
    GetProperty get = lib ? (GetProperty)(void (*)(void))GetProcAddress(lib, "SetupDiGetDevicePropertyW") : NULL;
    HDEVINFO all = SetupDiGetClassDevsA(&k_ports, NULL, NULL, DIGCF_PRESENT);
    if (all == INVALID_HANDLE_VALUE) return 0;
    for (DWORD i = 0; n < max && SetupDiEnumDeviceInfo(all, i, &dev); i++) {
        SerialInfo p = { .interface = -1 };
        char  id[256] = "", name[96] = "";
        DWORD size = sizeof p.path - 1, type = 0;
        HKEY  key = SetupDiOpenDevRegKey(all, &dev, DICS_FLAG_GLOBAL, 0, DIREG_DEV, KEY_READ);
        if (key == INVALID_HANDLE_VALUE) continue;
        LONG r = RegQueryValueExA(key, "PortName", NULL, &type, (BYTE *)p.path, &size);
        RegCloseKey(key);
        if (r != ERROR_SUCCESS || strncmp(p.path, "COM", 3) != 0) continue;      /* a printer's */
        SetupDiGetDeviceRegistryPropertyA(all, &dev, SPDRP_HARDWAREID, NULL, (BYTE *)id, sizeof id - 2, NULL);
        serial_read_id(id, &p);
        reported(get, all, &dev, name, sizeof name);
        if (p.interface >= 0) {            /* one of several: the device has a name too */
            set(p.part, sizeof p.part, name);
            reported_parent(get, dev.DevInst, p.product, sizeof p.product);
        } else {
            set(p.product, sizeof p.product, name);
        }
        if (!*p.product) {                 /* Windows' own, "USB Serial Device (COM5)" */
            SetupDiGetDeviceRegistryPropertyA(all, &dev, SPDRP_FRIENDLYNAME, NULL, (BYTE *)p.product, sizeof p.product - 1, NULL);
            char *tail = strstr(p.product, " (COM");
            if (tail) *tail = 0;
        }
        /* Windows keeps the maker's name to itself: the test ID will do. */
        judge(&p, p.vendor == 0x1209 && p.device == 0x0001 ? "Microgarbage OS" : "");
        out[n++] = p;
    }
    SetupDiDestroyDeviceInfoList(all);
    qsort(out, n, sizeof *out, in_order);
    return n;
}

/* ---- bytes ---- */

struct Serial { HANDLE port; };

static Serial *failed(const char *what) {
    snprintf(g_error, sizeof g_error, "%s (Windows error %lu)", what, (unsigned long)GetLastError());
    return NULL;
}

Serial *serial_open(const char *port) {
    char path[140];
    DCB  dcb = { .DCBlength = sizeof dcb };
    /* A read returns at once with what there is, or waits 2 ms for a byte. */
    COMMTIMEOUTS t = { MAXDWORD, MAXDWORD, 2, 0, 1000 };
    snprintf(path, sizeof path, "\\\\.\\%s", port);
    HANDLE h = CreateFileA(path, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE)
        return failed(GetLastError() == ERROR_ACCESS_DENIED ? "another program has it open" : "it can't be opened");
    dcb.BaudRate = 115200;
    dcb.ByteSize = 8;
    dcb.fBinary = TRUE;
    dcb.fDtrControl = DTR_CONTROL_ENABLE;
    dcb.fRtsControl = RTS_CONTROL_ENABLE;
    if (!SetCommState(h, &dcb) || !SetCommTimeouts(h, &t)) {
        failed("it can't be set up");
        CloseHandle(h);
        return NULL;
    }
    PurgeComm(h, PURGE_RXCLEAR);
    Serial *s = malloc(sizeof *s);
    if (!s) { CloseHandle(h); return failed("no memory"); }
    s->port = h;
    return s;
}

int serial_read(Serial *s, void *buf, size_t max) {
    DWORD n = 0;
    return ReadFile(s->port, buf, (DWORD)max, &n, NULL) ? (int)n : -1;
}

bool serial_write(Serial *s, const void *data, size_t bytes) {
    DWORD n = 0;
    return WriteFile(s->port, data, (DWORD)bytes, &n, NULL) && n == bytes;
}

void serial_close(Serial *s) {
    if (!s) return;
    EscapeCommFunction(s->port, CLRDTR);
    CloseHandle(s->port);
    free(s);
}

#else

/* ---- which there are ---- */

/* A line of a file in /sys. False, and "", if there's none. */
static bool line(const char *dir, const char *name, char *out, size_t size) {
    char path[PATH_MAX];
    *out = 0;
    if ((size_t)snprintf(path, sizeof path, "%s/%s", dir, name) >= sizeof path) return false;
    FILE *f = fopen(path, "r");
    if (!f) return false;
    bool got = fgets(out, (int)size, f) != NULL;
    fclose(f);
    out[strcspn(out, "\n")] = 0;
    return got;
}

static bool look(const char *root, const char *name, SerialInfo *p) {
    char dir[PATH_MAX], at[PATH_MAX], text[96], maker[96] = "";
    *p = (SerialInfo){ .interface = -1 };
    snprintf(dir, sizeof dir, "%s/sys/class/tty/%s", root, name);
    /* A PC has dozens of ttyS, and a type of 0 is one with no chip. */
    if (line(dir, "type", text, sizeof text) && atoi(text) == 0) return false;
    strncat(dir, "/device", sizeof dir - strlen(dir) - 1);
    if (!realpath(dir, at)) return false;              /* a console, or a pty */
    snprintf(p->path, sizeof p->path, "/dev/%s", name);
    /* Up from the port to the USB interface it's on, and the device that's part of. */
    for (char *slash; (slash = strrchr(at, '/')) != NULL && slash != at; *slash = 0) {
        if (line(at, "bInterfaceNumber", text, sizeof text)) {
            p->interface = (int)strtol(text, NULL, 16);
            line(at, "interface", p->part, sizeof p->part);
        }
        if (!line(at, "idVendor", text, sizeof text)) continue;
        p->vendor = (uint16_t)strtoul(text, NULL, 16);
        line(at, "idProduct", text, sizeof text);
        p->device = (uint16_t)strtoul(text, NULL, 16);
        line(at, "product", p->product, sizeof p->product);
        line(at, "manufacturer", maker, sizeof maker);
        break;
    }
    judge(p, maker);
    return true;
}

unsigned serial_list_in(const char *root, SerialInfo *out, unsigned max) {
    char     dir[PATH_MAX];
    unsigned n = 0;
    snprintf(dir, sizeof dir, "%s/sys/class/tty", root);
    DIR *d = opendir(dir);
    if (!d) return 0;
    for (struct dirent *e; n < max && (e = readdir(d)) != NULL;)
        if (e->d_name[0] != '.' && look(root, e->d_name, &out[n])) n++;
    closedir(d);
    qsort(out, n, sizeof *out, in_order);
    return n;
}

/* Who has them open, of the programs this user may look at: two programs on a
 * port each get some of its bytes, and not every terminal keeps others out. */
static void find_users(SerialInfo *ports, unsigned n) {
    DIR *procs = opendir("/proc");
    if (!procs) return;
    for (struct dirent *e; (e = readdir(procs)) != NULL;) {
        char dir[300], path[600], to[128];
        if (e->d_name[0] < '0' || e->d_name[0] > '9' || atol(e->d_name) == (long)getpid()) continue;
        snprintf(dir, sizeof dir, "/proc/%s", e->d_name);
        snprintf(path, sizeof path, "%s/fd", dir);
        DIR *fds = opendir(path);
        if (!fds) continue;
        for (struct dirent *f; (f = readdir(fds)) != NULL;) {
            snprintf(path, sizeof path, "%s/fd/%s", dir, f->d_name);
            ssize_t len = readlink(path, to, sizeof to - 1);
            if (len <= 0) continue;
            to[len] = 0;
            for (unsigned i = 0; i < n; i++)
                if (!strcmp(to, ports[i].path)) line(dir, "comm", ports[i].user, sizeof ports[i].user);
        }
        closedir(fds);
    }
    closedir(procs);
}

unsigned serial_list(SerialInfo *out, unsigned max) {
    unsigned n = serial_list_in("", out, max);
    find_users(out, n);
    return n;
}

/* ---- bytes ---- */

struct Serial { int fd; };

Serial *serial_open(const char *port) {
    struct termios t;
    SerialInfo who = { .interface = -1 };
    char real[PATH_MAX];
    if (realpath(port, real)) {                        /* a name in /dev/serial/by-id is a link */
        set(who.path, sizeof who.path, real);
        find_users(&who, 1);
        if (*who.user) { snprintf(g_error, sizeof g_error, "%s has it open", who.user); return NULL; }
    }
    /* Without waiting for a carrier, which not every UART has. */
    int fd = open(port, O_RDWR | O_NOCTTY | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0 || flock(fd, LOCK_EX | LOCK_NB) != 0 || ioctl(fd, TIOCEXCL) != 0 || tcgetattr(fd, &t) != 0 ||
        fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) & ~O_NONBLOCK) != 0) {
        set(g_error, sizeof g_error, errno == EBUSY || errno == EWOULDBLOCK ? "another program has it open"
            : errno == EACCES ? "this user may not open it (on most systems, the group dialout may)" : strerror(errno));
        if (fd >= 0) close(fd);
        return NULL;
    }
    t.c_iflag = 0;
    t.c_oflag = 0;
    t.c_lflag = 0;
    t.c_cflag = CS8 | CREAD | CLOCAL | HUPCL;          /* closing it says so to the board (DTR) */
    t.c_cc[VMIN] = 0;
    t.c_cc[VTIME] = 0;
    cfsetspeed(&t, B115200);
    Serial *s = malloc(sizeof *s);
    if (!s || tcsetattr(fd, TCSAFLUSH, &t) != 0) {
        set(g_error, sizeof g_error, "it can't be set up");
        free(s);
        close(fd);
        return NULL;
    }
    s->fd = fd;
    return s;
}

int serial_read(Serial *s, void *buf, size_t max) {
    struct pollfd p = { .fd = s->fd, .events = POLLIN };
    int r = poll(&p, 1, 2);
    if (r == 0 || (r < 0 && errno == EINTR)) return 0;
    if (r < 0 || !(p.revents & POLLIN)) return -1;
    ssize_t n = read(s->fd, buf, max);
    return n > 0 ? (int)n : n < 0 && (errno == EINTR || errno == EAGAIN) ? 0 : -1;
}

bool serial_write(Serial *s, const void *data, size_t bytes) {
    const char *p = data;
    while (bytes) {
        ssize_t n = write(s->fd, p, bytes);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return false;
        p += n;
        bytes -= (size_t)n;
    }
    return true;
}

void serial_close(Serial *s) {
    if (!s) return;
    close(s->fd);
    free(s);
}

#endif
