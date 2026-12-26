/*
 * stack_paint.h -- measure a stack's high-water by painting it (ADR-0025 D5, REQ-LOG-017).
 *
 * Fill the unused part of a stack with a known word at start-up; later, count how
 * many words at its far end (the lowest addresses, for a full-descending Cortex-M
 * stack) still hold that word. That count is the stack's minimum free words since
 * the paint, the same quantity uxTaskGetStackHighWaterMark() gives for a task.
 *
 * Used for the main stack (MSP), which FreeRTOS doesn't watch: interrupts and the
 * code before the scheduler run on it. Hardware-independent: the caller passes the
 * region (linker symbols and the current SP are target facts, kept in the node
 * apps). Host-tested in tests/test_stack_paint.c.
 *
 * Limits, stated once:
 *  - A word that happens to equal the pattern counts as free. The pattern is the
 *    one FreeRTOS uses (0xA5 bytes), unlikely as a saved register or a local.
 *  - Reading while an interrupt is pushing is harmless: the result is at worst one
 *    scan stale, and the next scan catches up (the minimum only ever moves down).
 */
#ifndef STACK_PAINT_H
#define STACK_PAINT_H

#include <stdint.h>

/* The word painted into unused stack (FreeRTOS: tskSTACK_FILL_BYTE 0xA5). */
#define STACK_PAINT_PATTERN  (0xA5A5A5A5UL)

/* Paint [lo, hi) with STACK_PAINT_PATTERN. Nothing happens when lo >= hi. */
void stack_paint_fill(uint32_t *lo, const uint32_t *hi);

/* Words from lo upward, up to hi, that still hold the pattern: the minimum free
 * words since the paint. Saturates at 0xFFFF (the event field is 16 bits). */
uint16_t stack_paint_free_words(const uint32_t *lo, const uint32_t *hi);

#endif /* STACK_PAINT_H */
