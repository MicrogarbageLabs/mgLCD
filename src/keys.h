/* ============================================================
 *  keys.h — this computer's key, and the boards it has paired with
 *
 *  In ~/.config/mgconsole (or $XDG_CONFIG_HOME/mgconsole), on Windows in
 *  %APPDATA%\mgConsole, or where $MGCONSOLE_KEYS says: "key", which is secret and
 *  only this user can read, and "boards", a line for each: its public key and
 *  its name. Whoever has a copy of "key" gets into the boards as this computer.
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#ifndef MGCONSOLE_KEYS_H
#define MGCONSOLE_KEYS_H

#include "secure/secure_link.h"

#include <stdbool.h>

/* This computer's key, made the first time. False: keys_error says why. */
bool keys_mine(SecKey *key);
const char *keys_error(void);

/* A board by its key's ID, which is only a hint (secure_link.h); by its key. */
bool keys_board(const uint8_t id[SEC_ID], SecPeer *board);
bool keys_add_board(const SecPeer *board);
bool keys_forget_board(const uint8_t id[SEC_ID]);
/* All of them, up to max. */
unsigned keys_boards(SecPeer *out, unsigned max);

void keys_to_text(const uint8_t key[32], char out[65]);
bool keys_from_text(const char *text, uint8_t key[32]);
/* What this computer calls itself. */
void keys_my_name(char out[SEC_NAME]);

#endif /* MGCONSOLE_KEYS_H */
