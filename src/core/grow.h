/* One growth routine for every dynamic array in the core, so the overflow
 * guard lives in exactly one place. */
#ifndef XIE_CORE_GROW_H
#define XIE_CORE_GROW_H

#include <stddef.h>
#include <stdlib.h>

/* Ensure *items holds at least `need` elements of `elem_size` bytes.
 * Returns 0 on success, -1 on overflow or allocation failure.
 * The newly allocated tail is NOT zeroed; callers that need zeroed memory
 * must clear it themselves. */
static int xie_grow(void **items, size_t *cap, size_t need, size_t elem_size)
{
    if (need <= *cap) return 0;
    if (elem_size == 0) return -1;

    size_t next = *cap ? *cap : 32;
    while (next < need) {
        if (next > (size_t)-1 / 2) return -1;
        next *= 2;
    }
    if (next > (size_t)-1 / elem_size) return -1;

    void *p = realloc(*items, next * elem_size);
    if (!p) return -1;
    *items = p;
    *cap = next;
    return 0;
}

#endif /* XIE_CORE_GROW_H */
