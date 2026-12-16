/* SPDX-License-Identifier: MIT */
#ifndef EMU_SCHEDULE_H
#define EMU_SCHEDULE_H
#include <stdint.h>
/* Stable ordering: callers scan cores in ascending ID, so ties retain the first. */
static inline int emu_deadline_before(uint64_t candidate, uint64_t current) { return candidate < current; }
#endif
