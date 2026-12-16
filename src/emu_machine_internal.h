/* SPDX-License-Identifier: MIT */
#ifndef EMU_MACHINE_INTERNAL_H
#define EMU_MACHINE_INTERNAL_H
#include "emu_machine.h"
/* Borrow a compatibility CPU. Its owner retains lifetime and reset control. */
emu_result_t emu_machine_bind_cpu(emu_machine_t *, const emu_cpu_backend_t *, void *, uint64_t deadline, uint32_t *);
emu_result_t emu_machine_sync_cpu(emu_machine_t *, uint32_t, uint64_t deadline, int enabled);
uint32_t emu_machine_run_borrowed(emu_machine_t *, uint32_t, uint32_t (*)(void *, uint32_t));
uint32_t emu_machine_step_borrowed(emu_machine_t *, uint32_t (*)(void *));
#endif
