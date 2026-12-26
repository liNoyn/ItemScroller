/* SPDX-License-Identifier: MIT
 * The key names used in HarnessKey::keys, and their Windows virtual-key codes.
 *
 * Keys are joined with ',': "LEFT_CONTROL,C". Letters, digits and F1..F24 are
 * written as they are. CONTROL, SHIFT and ALT without a side mean either side.
 * A key without a name is '#' and its code: "#223".
 */
#ifndef HARNESS_KEYS_H
#define HARNESS_KEYS_H

#include <stddef.h>
#include <string.h>

typedef struct HarnessKeyName {
    char const* name;
    int         code;
} HarnessKeyName;

static inline HarnessKeyName const* Harness_KeyNames(size_t* count) {
    static HarnessKeyName const names[] = {
        {"BUTTON_1", 0x01}, {"BUTTON_2", 0x02}, {"BUTTON_3", 0x04}, {"BUTTON_4", 0x05}, {"BUTTON_5", 0x06},
        {"BACKSPACE", 0x08}, {"TAB", 0x09}, {"ENTER", 0x0D}, {"SHIFT", 0x10}, {"CONTROL", 0x11}, {"ALT", 0x12},
        {"PAUSE", 0x13}, {"CAPS_LOCK", 0x14}, {"ESCAPE", 0x1B}, {"SPACE", 0x20}, {"PAGE_UP", 0x21},
        {"PAGE_DOWN", 0x22}, {"END", 0x23}, {"HOME", 0x24}, {"LEFT", 0x25}, {"UP", 0x26}, {"RIGHT", 0x27},
        {"DOWN", 0x28}, {"PRINT_SCREEN", 0x2C}, {"INSERT", 0x2D}, {"DELETE", 0x2E}, {"LEFT_SUPER", 0x5B},
        {"RIGHT_SUPER", 0x5C}, {"MENU", 0x5D}, {"KP_0", 0x60}, {"KP_1", 0x61}, {"KP_2", 0x62}, {"KP_3", 0x63},
        {"KP_4", 0x64}, {"KP_5", 0x65}, {"KP_6", 0x66}, {"KP_7", 0x67}, {"KP_8", 0x68}, {"KP_9", 0x69},
        {"KP_MULTIPLY", 0x6A}, {"KP_ADD", 0x6B}, {"KP_SUBTRACT", 0x6D}, {"KP_DECIMAL", 0x6E}, {"KP_DIVIDE", 0x6F},
        {"NUM_LOCK", 0x90}, {"SCROLL_LOCK", 0x91}, {"LEFT_SHIFT", 0xA0}, {"RIGHT_SHIFT", 0xA1},
        {"LEFT_CONTROL", 0xA2}, {"RIGHT_CONTROL", 0xA3}, {"LEFT_ALT", 0xA4}, {"RIGHT_ALT", 0xA5},
        {"SEMICOLON", 0xBA}, {"EQUAL", 0xBB}, {"COMMA", 0xBC}, {"MINUS", 0xBD}, {"PERIOD", 0xBE}, {"SLASH", 0xBF},
        {"GRAVE_ACCENT", 0xC0}, {"LEFT_BRACKET", 0xDB}, {"BACKSLASH", 0xDC}, {"RIGHT_BRACKET", 0xDD},
        {"APOSTROPHE", 0xDE},
    };
    *count = sizeof(names) / sizeof(names[0]);
    return names;
}

/* Writes the name of a virtual-key code (1..255); 16 bytes are always enough.
 * Returns 0 and writes "" for another code or a buffer that is too small. */
static inline int Harness_KeyNameOf(int code, char* out, size_t capacity) {
    char                  own[8];
    char const*           name  = own;
    size_t                count = 0, i;
    HarnessKeyName const* names = Harness_KeyNames(&count);
    if (!out || capacity == 0) return 0;
    out[0] = '\0';
    if (code < 1 || code > 255) return 0;
    for (i = 0; i < count && names[i].code != code; ++i) {}
    if (i < count) {
        name = names[i].name;
    } else if ((code >= '0' && code <= '9') || (code >= 'A' && code <= 'Z')) {
        own[0] = (char)code;
        own[1] = '\0';
    } else {
        int    number = code >= 0x70 && code <= 0x87 ? code - 0x6F : code;
        size_t n      = 0;
        own[n++]      = number == code ? '#' : 'F';
        if (number >= 100) own[n++] = (char)('0' + number / 100);
        if (number >= 10) own[n++] = (char)('0' + number / 10 % 10);
        own[n++] = (char)('0' + number % 10);
        own[n]   = '\0';
    }
    if (strlen(name) >= capacity) return 0;
    memcpy(out, name, strlen(name) + 1);
    return 1;
}

/* The code of one upper-case name without spaces; 0 when it is unknown. */
static inline int Harness_KeyCodeOf(char const* name, size_t size) {
    int code;
    for (code = 1; code <= 255; ++code) {
        char own[16];
        if (Harness_KeyNameOf(code, own, sizeof(own)) && strlen(own) == size && memcmp(own, name, size) == 0) return code;
    }
    return 0;
}

#endif /* HARNESS_KEYS_H */
