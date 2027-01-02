/* keymap.h — hxui's keys as a USB keyboard's. Public domain (CC0). No warranty. */
#ifndef MGCONSOLE_KEYMAP_H
#define MGCONSOLE_KEYMAP_H

#include <stdint.h>

/* hxui names a printable key by what it types unshifted, so this is its place
 * on a US keyboard; on another layout, some keys land elsewhere. 0: none. */
uint8_t usage_of(uint32_t key);

#endif /* MGCONSOLE_KEYMAP_H */
