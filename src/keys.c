#define _GNU_SOURCE
/* ============================================================
 *  keys.c — see keys.h. Public domain (CC0). No warranty.
 * ============================================================ */
#include "keys.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#include <direct.h>
#include <fcntl.h>
#include <io.h>
#include <sys/stat.h>
BOOLEAN NTAPI SystemFunction036(PVOID, ULONG);     /* RtlGenRandom, in advapi32 */
static bool system_random(void *out, size_t n) { return SystemFunction036(out, (ULONG)n); }
static int  make_dir(const char *p) { return _mkdir(p); }
/* The profile's own permissions keep other users out. */
static int  make_secret(const char *p) { return _open(p, _O_WRONLY | _O_CREAT | _O_EXCL | _O_BINARY, _S_IREAD | _S_IWRITE); }
static bool replace(const char *from, const char *to) { return MoveFileExA(from, to, MOVEFILE_REPLACE_EXISTING) != 0; }
#define fdopen _fdopen
#else
#include <fcntl.h>
#include <sys/random.h>
#include <sys/stat.h>
#include <unistd.h>
static bool system_random(void *out, size_t n) { return getrandom(out, n, 0) == (ssize_t)n; }
static int  make_dir(const char *p) { return mkdir(p, 0700); }
static int  make_secret(const char *p) { return open(p, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600); }
static bool replace(const char *from, const char *to) { return rename(from, to) == 0; }
#endif

static char g_error[700];
const char *keys_error(void) { return g_error; }
static bool failed(const char *what, const char *path) {
    snprintf(g_error, sizeof g_error, "%s %s: %s", what, path, strerror(errno));
    return false;
}

/* The folder's file. */
static bool file_path(const char *name, char *out, size_t size) {
    const char *set = getenv("MGCONSOLE_KEYS");
    char dir[500];
#ifdef _WIN32
    const char *base = getenv("APPDATA"), *tail = "\\mgConsole";
#else
    const char *base = getenv("XDG_CONFIG_HOME"), *tail = "/mgconsole";
    char home[400];
    if (!base || !*base) {
        const char *h = getenv("HOME");
        snprintf(home, sizeof home, "%s/.config", h ? h : "");
        base = h ? home : NULL;
        if (base) (void)make_dir(base);
    }
#endif
    if (set && *set) snprintf(dir, sizeof dir, "%s", set);
    else if (base)   snprintf(dir, sizeof dir, "%s%s", base, tail);
    else { snprintf(g_error, sizeof g_error, "there's no home folder to keep the key in"); return false; }
    if (make_dir(dir) != 0 && errno != EEXIST) return failed("can't make", dir);
    return (size_t)snprintf(out, size, "%s/%s", dir, name) < size;
}

void keys_to_text(const uint8_t key[32], char out[65]) {
    for (int i = 0; i < 32; i++) snprintf(out + 2 * i, 3, "%02x", key[i]);
}

bool keys_from_text(const char *t, uint8_t key[32]) {
    for (int i = 0; i < 64; i++) {
        char c = t[i];
        int  v = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
        if (v < 0) return false;
        key[i / 2] = (uint8_t)(i & 1 ? key[i / 2] | v : v << 4);
    }
    return !t[64] || strchr(" \r\n", t[64]);
}

bool keys_mine(SecKey *key) {
    char    path[600], line[80] = "";
    uint8_t secret[32];
    sec_set_random(system_random);
    if (!file_path("key", path, sizeof path)) return false;
    FILE *f = fopen(path, "r");
    if (f) {
        bool ok = fgets(line, sizeof line, f) && strlen(line) >= 64 && keys_from_text(line, secret);
        fclose(f);
        if (ok) sec_key_from(key, secret);
        else    snprintf(g_error, sizeof g_error, "%s isn't a key. Without it, boards that know this computer have to be told its new one", path);
        sec_wipe(line, sizeof line);
        sec_wipe(secret, sizeof secret);
        return ok;
    }
    if (errno != ENOENT) return failed("can't read", path);
    if (!sec_key_make(key)) { snprintf(g_error, sizeof g_error, "the system gave no random numbers"); return false; }
    int fd = make_secret(path);
    if (fd < 0 || !(f = fdopen(fd, "w"))) return failed("can't write", path);
    keys_to_text(key->secret, line);
    bool ok = fprintf(f, "%s\n", line) > 0;
    ok = fclose(f) == 0 && ok;
    sec_wipe(line, sizeof line);
    if (!ok) { failed("can't write", path); remove(path); }
    return ok;
}

unsigned keys_boards(SecPeer *out, unsigned max) {
    char     path[600], line[200];
    unsigned n = 0;
    FILE    *f = file_path("boards", path, sizeof path) ? fopen(path, "r") : NULL;
    while (f && n < max && fgets(line, sizeof line, f)) {
        SecPeer p;
        memset(&p, 0, sizeof p);
        if (strlen(line) < 64 || !keys_from_text(line, p.public_key)) continue;
        line[strcspn(line, "\r\n")] = 0;
        if (line[64]) snprintf(p.name, sizeof p.name, "%.*s", SEC_NAME - 1, line + 65);
        out[n++] = p;
    }
    if (f) fclose(f);
    return n;
}

enum { MOST = 256 };
static bool is(const SecPeer *b, const uint8_t id[SEC_ID]) {
    uint8_t its[SEC_ID];
    sec_key_id(b->public_key, its);
    return memcmp(its, id, SEC_ID) == 0;
}

bool keys_board(const uint8_t id[SEC_ID], SecPeer *board) {
    static SecPeer all[MOST];
    unsigned n = keys_boards(all, MOST);
    for (unsigned i = 0; i < n; i++) if (is(&all[i], id)) { *board = all[i]; return true; }
    return false;
}

/* Without the one whose ID it is, and with `more`. */
static bool rewrite(const uint8_t id[SEC_ID], const SecPeer *more) {
    static SecPeer all[MOST];
    char     path[600], temp[610], key[65];
    unsigned n = keys_boards(all, MOST);
    if (!file_path("boards", path, sizeof path)) return false;
    snprintf(temp, sizeof temp, "%s.new", path);
    FILE *f = fopen(temp, "w");
    if (!f) return failed("can't write", temp);
    bool ok = true;
    for (unsigned i = 0; i < n + 1; i++) {
        const SecPeer *b = i < n ? &all[i] : more;
        if (!b || (i < n && is(b, id))) continue;
        keys_to_text(b->public_key, key);
        ok = fprintf(f, "%s %s\n", key, b->name) > 0 && ok;
    }
    ok = fclose(f) == 0 && ok;
    return (ok && replace(temp, path)) || failed("can't write", path);
}

bool keys_add_board(const SecPeer *board) {
    uint8_t id[SEC_ID];
    sec_key_id(board->public_key, id);
    return rewrite(id, board);
}
bool keys_forget_board(const uint8_t id[SEC_ID]) { return rewrite(id, NULL); }

void keys_my_name(char out[SEC_NAME]) {
    char name[256] = "";
#ifdef _WIN32
    DWORD n = sizeof name;
    if (!GetComputerNameA(name, &n)) *name = 0;
#else
    if (gethostname(name, sizeof name - 1) != 0) *name = 0;
#endif
    snprintf(out, SEC_NAME, "%.*s", SEC_NAME - 1, *name ? name : "a computer");
}
