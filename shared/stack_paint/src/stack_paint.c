/*
 * stack_paint.c -- see stack_paint.h (ADR-0025 D5, REQ-LOG-017).
 *
 * MISRA C:2012: pointer comparison (18.3) is only ever between pointers into the one
 * region the caller passes; no pointer arithmetic leaves [lo, hi].
 */
#include "stack_paint.h"

#define FREE_WORDS_MAX  (0xFFFFUL)

/* @impl REQ-LOG-017 : paint the unused part of the main stack at start-up */
void stack_paint_fill(uint32_t *lo, const uint32_t *hi)
{
    uint32_t *p = lo;

    while (p < hi)
    {
        *p = STACK_PAINT_PATTERN;
        p++;
    }
}

/* @impl REQ-LOG-017 : minimum free words = painted words still intact from the far end */
uint16_t stack_paint_free_words(const uint32_t *lo, const uint32_t *hi)
{
    const uint32_t *p = lo;
    uint32_t n = 0U;

    while ((p < hi) && (*p == STACK_PAINT_PATTERN) && (n < FREE_WORDS_MAX))
    {
        n++;
        p++;
    }
    return (uint16_t)n;
}
