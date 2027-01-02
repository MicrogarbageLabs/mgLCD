/* keymap.c — see keymap.h. Public domain (CC0). No warranty. */
#include "keymap.h"

#include "hxui.h"
#include "input/input_events.h"

#include <string.h>

uint8_t usage_of(uint32_t key) {
    static const char k_typed[] = "1234567890\r\x1B\b\t -=[]\\\x01;'`,./";
    static const uint8_t k_moves[] = {                     /* from HXU_KEY_LEFT */
        INPUT_KEY_LEFT, INPUT_KEY_RIGHT, INPUT_KEY_UP, INPUT_KEY_DOWN, INPUT_KEY_HOME, INPUT_KEY_END,
        INPUT_KEY_PAGE_UP, INPUT_KEY_PAGE_DOWN, INPUT_KEY_INSERT,
        INPUT_KEY_LEFT_SHIFT, INPUT_KEY_LEFT_CTRL, INPUT_KEY_LEFT_ALT, INPUT_KEY_LEFT_GUI,
    };
    if (key >= 'a' && key <= 'z') return (uint8_t)(INPUT_KEY_A + (key - 'a'));
    if (key == HXU_KEY_DELETE) return INPUT_KEY_DELETE;
    if (key >= HXU_KEY_LEFT && key <= HXU_KEY_SUPER) return k_moves[key - HXU_KEY_LEFT];
    if (key >= HXU_KEY_F1 && key < HXU_KEY_F1 + 12) return (uint8_t)(INPUT_KEY_F1 + (key - HXU_KEY_F1));
    const char *at = key && key < 128 ? strchr(k_typed, (int)key) : NULL;
    return at ? (uint8_t)(INPUT_KEY_1 + (at - k_typed)) : 0;
}
