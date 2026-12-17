/* SPDX-License-Identifier: MIT */
#ifndef EMU_WCET_H
#define EMU_WCET_H
#include "emu_machine.h"
#include <stddef.h>
#include <stdint.h>
#if defined(__wasm__)
#pragma GCC visibility push(default)
#endif
#ifdef __cplusplus
extern "C" {
#endif

#define EMU_WCET_MAX_CORES 8u
#define EMU_WCET_MAX_ROUTINES 256u
#define EMU_WCET_MAX_LOOPS 256u
#define EMU_WCET_MAX_EDGES 256u
#define EMU_WCET_MAX_ISR_CALLEES 512u
#define EMU_WCET_CALL_STACK_MAX 64u

typedef struct {
    uint64_t entry_pc;
    uint32_t core;
    uint32_t exception_num;
    uint8_t is_isr;
    uint64_t calls;
    uint64_t min_cycles;
    uint64_t max_cycles;
    uint64_t max_self_cycles;
    uint64_t total_cycles;
} emu_wcet_routine_t;

typedef struct {
    uint64_t branch_pc;
    uint64_t target_pc;
    uint32_t core;
    uint64_t executions;
    uint64_t min_iters;
    uint64_t max_iters;
    uint64_t total_iters;
} emu_wcet_loop_t;

typedef struct {
    uint64_t src_pc;
    uint64_t dst_pc;
    uint32_t core;
    uint8_t is_call;
    uint64_t count;
} emu_wcet_edge_t;

typedef struct {
    uint32_t core;
    uint32_t exception_num;
    uint64_t callee_pc;
} emu_wcet_isr_callee_t;

typedef struct {
    uint64_t count;
    uint64_t cycles;
} emu_wcet_class_stats_t;

typedef struct {
    uint64_t instructions;
    uint64_t cycles;
    uint64_t mem_ops;
    uint64_t interrupts;
    uint64_t exceptions;
    uint64_t interrupt_cycles;
    emu_wcet_class_stats_t classes[EMU_INSN_CLASS_COUNT];
} emu_wcet_core_stats_t;

typedef struct emu_wcet_profiler emu_wcet_profiler_t;

emu_wcet_profiler_t *emu_wcet_create(void);
void emu_wcet_destroy(emu_wcet_profiler_t *);
void emu_wcet_reset(emu_wcet_profiler_t *);

/* Attach profiler as the machine's trace observer (NULL detaches). */
void emu_wcet_attach(emu_machine_t *, emu_wcet_profiler_t *);
/* Feed an architecture-neutral execution event directly. */
void emu_wcet_on_event(emu_wcet_profiler_t *, const emu_execution_event_t *);

uint32_t emu_wcet_routine_count(const emu_wcet_profiler_t *);
emu_result_t emu_wcet_routine_info(const emu_wcet_profiler_t *, uint32_t index, emu_wcet_routine_t *);
uint32_t emu_wcet_loop_count(const emu_wcet_profiler_t *);
emu_result_t emu_wcet_loop_info(const emu_wcet_profiler_t *, uint32_t index, emu_wcet_loop_t *);
uint32_t emu_wcet_edge_count(const emu_wcet_profiler_t *);
emu_result_t emu_wcet_edge_info(const emu_wcet_profiler_t *, uint32_t index, emu_wcet_edge_t *);
uint32_t emu_wcet_isr_callee_count(const emu_wcet_profiler_t *);
emu_result_t emu_wcet_isr_callee_info(const emu_wcet_profiler_t *, uint32_t index, emu_wcet_isr_callee_t *);
emu_result_t emu_wcet_core_stats(const emu_wcet_profiler_t *, uint32_t core, emu_wcet_core_stats_t *);

/* Scalar field getters for WASM/FFI callers. */
uint64_t emu_wcet_routine_field(const emu_wcet_profiler_t *, uint32_t index, uint32_t field);
uint64_t emu_wcet_loop_field(const emu_wcet_profiler_t *, uint32_t index, uint32_t field);
uint64_t emu_wcet_edge_field(const emu_wcet_profiler_t *, uint32_t index, uint32_t field);
uint64_t emu_wcet_isr_callee_field(const emu_wcet_profiler_t *, uint32_t index, uint32_t field);
uint64_t emu_wcet_core_class_count(const emu_wcet_profiler_t *, uint32_t core, uint32_t insn_class);
uint64_t emu_wcet_core_class_cycles(const emu_wcet_profiler_t *, uint32_t core, uint32_t insn_class);
uint64_t emu_wcet_core_metric(const emu_wcet_profiler_t *, uint32_t core, uint32_t metric);
uint64_t emu_wcet_overflow_count(const emu_wcet_profiler_t *);

#ifdef __cplusplus
}
#endif
#if defined(__wasm__)
#pragma GCC visibility pop
#endif
#endif
