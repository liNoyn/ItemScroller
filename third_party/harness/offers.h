/* SPDX-License-Identifier: MIT
 * Offers: how mods find each other's data without knowing each other's names.
 *
 *     Mod A --+                      +-- Mod D
 *     Mod B --+-- "block textures" --+-- Mod E
 *     Mod C --+                      +-- Mod F
 *
 * An offer is an ordinary Harness resource. Its type is the contract it
 * follows, so a consumer looks for the type, never for a mod. Its data is
 * text, one "key value" per line:
 *
 *     prefix mymod:tex/
 *     priority 100
 *     item textures/blocks/stone.png
 *     item textures/blocks/dirt.png
 *
 * Each item is the resource "<prefix><item>", here
 * "mymod:tex/textures/blocks/stone.png". What the items mean and which type
 * they have is up to the contract.
 *
 * Provider: make the items available first, set the offer last. After any
 * change to the items, set the offer again. close() withdraws everything.
 * Consumer: when several offers have the same item, the highest priority wins;
 * for equal priorities, the offer whose name sorts first.
 *
 * Rules for the text: "prefix" appears once and lies in the provider's own
 * namespace. "priority" is optional (0). Ignore lines with unknown keys.
 *
 * Contract names: "harness.*" are the shared ones below. Anybody may use their
 * own, "<namespace>.<name>.v<number>", without asking. An incompatible change
 * needs a new number.
 *
 * harness/offers.hpp does all of this for C++20.
 */
#ifndef HARNESS_OFFERS_H
#define HARNESS_OFFERS_H

#include <stddef.h>
#include <string.h>

/* Block pictures that replace the game's.
 *   item: path in a Bedrock resource pack with its extension,
 *         "textures/blocks/stone.png"
 *   type: "image/png"; readable from any thread
 * Leave out pictures that are the same as the game's. */
#define HARNESS_CONTRACT_BLOCK_TEXTURES "harness.block-textures.v1"

typedef struct HarnessOfferReader {
    char const* next;
    char const* end;
} HarnessOfferReader;

/* One line; key and value are not zero-terminated. */
typedef struct HarnessOfferLine {
    char const* key;
    size_t      keySize;
    char const* value;
    size_t      valueSize;
} HarnessOfferLine;

/* Start with { data, data + size }. Returns 0 at the end. */
static inline int Harness_NextOfferLine(HarnessOfferReader* reader, HarnessOfferLine* line) {
    while (reader->next < reader->end) {
        char const* begin = reader->next;
        char const* stop  = (char const*)memchr(begin, '\n', (size_t)(reader->end - begin));
        char const* space;
        if (!stop) stop = reader->end;
        reader->next = stop < reader->end ? stop + 1 : stop;
        if (stop > begin && stop[-1] == '\r') --stop;
        space = stop > begin ? (char const*)memchr(begin, ' ', (size_t)(stop - begin)) : NULL;
        if (!space || space == begin || space + 1 == stop) continue; /* not "key value" */
        line->key       = begin;
        line->keySize   = (size_t)(space - begin);
        line->value     = space + 1;
        line->valueSize = (size_t)(stop - space - 1);
        return 1;
    }
    return 0;
}

static inline int Harness_OfferKeyIs(HarnessOfferLine const* line, char const* key) {
    return line->keySize == strlen(key) && memcmp(line->key, key, line->keySize) == 0;
}

#endif /* HARNESS_OFFERS_H */
