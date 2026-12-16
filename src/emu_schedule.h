/* SPDX-License-Identifier: MIT */
#ifndef EMU_SCHEDULE_H
#define EMU_SCHEDULE_H
#include <stddef.h>
#include <stdint.h>
typedef struct {
    uint64_t deadline;
    int enabled;
} emu_schedule_slot_t;
/* Slots may be embedded as the first member of a larger CPU record. */
static inline uint32_t emu_schedule_next(const void *slots, size_t stride, uint32_t count) {
    if (count == 1) return ((const emu_schedule_slot_t *)slots)->enabled ? 0 : UINT32_MAX;
    if (count == 2) {
        const emu_schedule_slot_t *a = slots, *b = (const emu_schedule_slot_t *)((const uint8_t *)slots + stride);
        if (!a->enabled) return b->enabled ? 1 : UINT32_MAX;
        return b->enabled && b->deadline < a->deadline ? 1 : 0;
    }
    uint32_t best = UINT32_MAX;
    uint64_t deadline = UINT64_MAX;
    for (uint32_t i = 0; i < count; ++i) {
        const emu_schedule_slot_t *s = (const emu_schedule_slot_t *)((const uint8_t *)slots + i * stride);
        if (s->enabled && (best == UINT32_MAX || s->deadline < deadline)) {
            best = i;
            deadline = s->deadline;
        }
    }
    return best;
}
static inline uint64_t emu_schedule_time(const void *slots, size_t stride, uint32_t count, uint64_t fallback) {
    uint32_t i = emu_schedule_next(slots, stride, count);
    if (i == UINT32_MAX) return fallback;
    return ((const emu_schedule_slot_t *)((const uint8_t *)slots + i * stride))->deadline;
}
#endif
