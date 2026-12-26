/* SPDX-License-Identifier: MIT
 * Shared naming and media-type conventions for Harness-connected mods.
 * Header-only constants; optional to include.
 */
#ifndef HARNESS_CONVENTIONS_H
#define HARNESS_CONVENTIONS_H

/* Common resource media / schema types */
#define HARNESS_TYPE_OCTET_STREAM "application/octet-stream"
#define HARNESS_TYPE_JSON         "application/json"
#define HARNESS_TYPE_TEXT_PLAIN   "text/plain"
#define HARNESS_TYPE_PNG          "image/png"
#define HARNESS_TYPE_RGBA8        "image/x-rgba8"
#define HARNESS_TYPE_LANG_MAP     "harness.lang.v1"

/* Common HUD group suggestions */
#define HARNESS_HUD_GROUP_GENERAL "General"
#define HARNESS_HUD_GROUP_PERF    "Performance"
#define HARNESS_HUD_GROUP_WORLD   "World"
#define HARNESS_HUD_GROUP_PACKS   "Packs"
#define HARNESS_HUD_GROUP_SHADER  "Shader"

/* Common event hook priorities */
#define HARNESS_PRIORITY_HIGHEST  1000
#define HARNESS_PRIORITY_HIGH     100
#define HARNESS_PRIORITY_NORMAL   0
#define HARNESS_PRIORITY_LOW      -100
#define HARNESS_PRIORITY_MONITOR  -1000

/* Copies a UTF-8 string into a HarnessValue STRING output buffer. A string that
 * does not fit is cut between two characters. */
#include <stddef.h>
#include <stdint.h>
#include <string.h>

static inline void Harness_WriteStringValue(char* dst, uint32_t capacity, char const* src) {
    if (!dst || capacity == 0) return;
    if (!src) {
        dst[0] = '\0';
        return;
    }
    size_t len = strlen(src);
    if (len >= (size_t)capacity) {
        len = (size_t)capacity - 1u;
        while (len > 0 && ((unsigned char)src[len] & 0xC0u) == 0x80u) --len;
    }
    if (len > 0) {
        memcpy(dst, src, len);
    }
    dst[len] = '\0';
}

#endif /* HARNESS_CONVENTIONS_H */
