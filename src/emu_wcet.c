/* SPDX-License-Identifier: MIT */
#include "emu_wcet.h"
#include <stdlib.h>
#include <string.h>

typedef struct {
    uint64_t entry_pc;
    uint64_t return_pc;
    uint64_t start_cycle;
    uint64_t child_cycles;
    uint32_t exception_num;
    uint8_t is_isr;
} wcet_frame_t;

typedef struct {
    emu_wcet_loop_t pub;
    uint64_t active_iters;
    uint32_t active_depth;
} wcet_loop_slot_t;

typedef struct {
    emu_wcet_core_stats_t stats;
    uint32_t stack_depth;
    uint32_t active_exception;
    uint8_t in_exception;
    wcet_frame_t stack[EMU_WCET_CALL_STACK_MAX];
} wcet_core_state_t;

struct emu_wcet_profiler {
    wcet_core_state_t cores[EMU_WCET_MAX_CORES];
    uint32_t routine_count;
    uint32_t loop_count;
    uint32_t edge_count;
    uint32_t isr_callee_count;
    uint64_t overflow_count;
    emu_wcet_routine_t routines[EMU_WCET_MAX_ROUTINES];
    wcet_loop_slot_t loops[EMU_WCET_MAX_LOOPS];
    emu_wcet_edge_t edges[EMU_WCET_MAX_EDGES];
    emu_wcet_isr_callee_t isr_callees[EMU_WCET_MAX_ISR_CALLEES];
};

emu_wcet_profiler_t *emu_wcet_create(void) { return calloc(1, sizeof(emu_wcet_profiler_t)); }

void emu_wcet_destroy(emu_wcet_profiler_t *p) { free(p); }

void emu_wcet_reset(emu_wcet_profiler_t *p) {
    if (p) memset(p, 0, sizeof(*p));
}

static void trace_adapter(void *ctx, const emu_execution_event_t *event) { emu_wcet_on_event((emu_wcet_profiler_t *)ctx, event); }

void emu_wcet_attach(emu_machine_t *m, emu_wcet_profiler_t *p) {
    if (!m) return;
    emu_machine_set_trace(m, p ? trace_adapter : NULL, p);
}

static void record_routine(emu_wcet_profiler_t *p, uint32_t core, uint64_t entry_pc, uint32_t exc_num, uint8_t is_isr, uint64_t inclusive,
                           uint64_t self_cycles) {
    for (uint32_t i = 0; i < p->routine_count; ++i) {
        emu_wcet_routine_t *r = &p->routines[i];
        if (r->core == core && r->entry_pc == entry_pc && r->exception_num == exc_num && r->is_isr == is_isr) {
            r->calls++;
            if (inclusive < r->min_cycles) r->min_cycles = inclusive;
            if (inclusive > r->max_cycles) r->max_cycles = inclusive;
            if (self_cycles > r->max_self_cycles) r->max_self_cycles = self_cycles;
            r->total_cycles += inclusive;
            return;
        }
    }
    if (p->routine_count < EMU_WCET_MAX_ROUTINES) {
        emu_wcet_routine_t *r = &p->routines[p->routine_count++];
        r->entry_pc = entry_pc;
        r->core = core;
        r->exception_num = exc_num;
        r->is_isr = is_isr;
        r->calls = 1u;
        r->min_cycles = inclusive;
        r->max_cycles = inclusive;
        r->max_self_cycles = self_cycles;
        r->total_cycles = inclusive;
    } else {
        p->overflow_count++;
    }
}

static void record_edge(emu_wcet_profiler_t *p, uint32_t core, uint64_t src_pc, uint64_t dst_pc, uint8_t is_call) {
    for (uint32_t i = 0; i < p->edge_count; ++i) {
        emu_wcet_edge_t *e = &p->edges[i];
        if (e->core == core && e->src_pc == src_pc && e->dst_pc == dst_pc) {
            e->count++;
            return;
        }
    }
    if (p->edge_count < EMU_WCET_MAX_EDGES) {
        emu_wcet_edge_t *e = &p->edges[p->edge_count++];
        e->src_pc = src_pc;
        e->dst_pc = dst_pc;
        e->core = core;
        e->is_call = is_call;
        e->count = 1u;
    } else {
        p->overflow_count++;
    }
}

static void record_isr_callee(emu_wcet_profiler_t *p, uint32_t core, uint32_t exc_num, uint64_t callee_pc) {
    for (uint32_t i = 0; i < p->isr_callee_count; ++i) {
        emu_wcet_isr_callee_t *c = &p->isr_callees[i];
        if (c->core == core && c->exception_num == exc_num && c->callee_pc == callee_pc) return;
    }
    if (p->isr_callee_count < EMU_WCET_MAX_ISR_CALLEES) {
        emu_wcet_isr_callee_t *c = &p->isr_callees[p->isr_callee_count++];
        c->core = core;
        c->exception_num = exc_num;
        c->callee_pc = callee_pc;
    }
}

static void close_loop(wcet_loop_slot_t *slot, uint64_t iters) {
    if (iters == 0u) return;
    slot->pub.executions++;
    if (slot->pub.min_iters == 0u || iters < slot->pub.min_iters) slot->pub.min_iters = iters;
    if (iters > slot->pub.max_iters) slot->pub.max_iters = iters;
    slot->pub.total_iters += iters;
    slot->active_iters = 0u;
    slot->active_depth = 0u;
}

static void close_loops_for_depth(emu_wcet_profiler_t *p, uint32_t core, uint32_t depth) {
    for (uint32_t i = 0; i < p->loop_count; ++i) {
        wcet_loop_slot_t *slot = &p->loops[i];
        if (slot->pub.core == core && slot->active_iters > 0u && slot->active_depth >= depth) {
            close_loop(slot, slot->active_iters);
        }
    }
}

static void unwind_exception(emu_wcet_profiler_t *p, uint32_t core, wcet_core_state_t *cs) {
    while (cs->stack_depth > 0u) {
        close_loops_for_depth(p, core, cs->stack_depth);
        wcet_frame_t frame = cs->stack[--cs->stack_depth];
        uint64_t inclusive = cs->stats.cycles >= frame.start_cycle ? (cs->stats.cycles - frame.start_cycle) : 0u;
        uint64_t self_cycles = inclusive >= frame.child_cycles ? (inclusive - frame.child_cycles) : 0u;
        record_routine(p, core, frame.entry_pc, frame.exception_num, frame.is_isr, inclusive, self_cycles);
        if (cs->stack_depth > 0u) cs->stack[cs->stack_depth - 1u].child_cycles += inclusive;
        if (frame.is_isr) {
            cs->stats.interrupt_cycles += inclusive;
            break;
        }
    }
}

void emu_wcet_on_event(emu_wcet_profiler_t *p, const emu_execution_event_t *event) {
    if (!p || !event || event->core >= EMU_WCET_MAX_CORES) return;
    uint32_t core = event->core;
    wcet_core_state_t *cs = &p->cores[core];
    uint64_t cycle_before = cs->stats.cycles;
    cs->stats.cycles += event->cycles;
    cs->stats.mem_ops += event->mem_ops;
    if (event->length > 0u) cs->stats.instructions++;
    if (event->insn_class < EMU_INSN_CLASS_COUNT) {
        cs->stats.classes[event->insn_class].count++;
        cs->stats.classes[event->insn_class].cycles += event->cycles;
    }

    /* Interrupt or synchronous exception entry (preserving valid cause 0, e.g. RISC-V insn misaligned) */
    if (event->outcome == EMU_INTERRUPT || event->outcome == EMU_EXCEPTION) {
        if (event->outcome == EMU_INTERRUPT)
            cs->stats.interrupts++;
        else
            cs->stats.exceptions++;
        if (cs->stack_depth < EMU_WCET_CALL_STACK_MAX) {
            wcet_frame_t *frame = &cs->stack[cs->stack_depth++];
            frame->entry_pc = event->next_address;
            frame->return_pc = event->address;
            frame->start_cycle = cycle_before;
            frame->child_cycles = 0u;
            frame->exception_num = event->exception;
            frame->is_isr = 1u;
        }
        cs->active_exception = event->exception;
        cs->in_exception = 1u;
        return;
    }

    /* Exception return */
    if (event->insn_class == EMU_INSN_EXCEPTION_RETURN) {
        unwind_exception(p, core, cs);
        cs->in_exception = 0u;
        cs->active_exception = 0u;
        for (int i = (int)cs->stack_depth - 1; i >= 0; --i) {
            if (cs->stack[i].is_isr) {
                cs->in_exception = 1u;
                cs->active_exception = cs->stack[i].exception_num;
                break;
            }
        }
        return;
    }

    /* Calls (direct and indirect) */
    if (event->insn_class == EMU_INSN_CALL || event->insn_class == EMU_INSN_INDIRECT_CALL) {
        if (event->insn_class == EMU_INSN_INDIRECT_CALL || (event->flags & EMU_INSN_FLAG_INDIRECT)) {
            record_edge(p, core, event->address, event->next_address, 1u);
        }
        if (cs->in_exception)
            record_isr_callee(p, core, cs->active_exception, event->next_address);
        else if (event->exception > 0u)
            record_isr_callee(p, core, event->exception, event->next_address);
        if (cs->stack_depth < EMU_WCET_CALL_STACK_MAX) {
            wcet_frame_t *frame = &cs->stack[cs->stack_depth++];
            frame->entry_pc = event->next_address;
            frame->return_pc = event->address + event->length;
            frame->start_cycle = cs->stats.cycles;
            frame->child_cycles = 0u;
            frame->exception_num = 0u;
            frame->is_isr = 0u;
        }
        return;
    }

    /* Indirect branch (switch tables, computed jumps) */
    if (event->insn_class == EMU_INSN_INDIRECT_BRANCH) {
        record_edge(p, core, event->address, event->next_address, 0u);
    }

    /* Function return matched against call-stack return address */
    if (cs->stack_depth > 0u) {
        wcet_frame_t *top = &cs->stack[cs->stack_depth - 1u];
        if (!top->is_isr && event->next_address == top->return_pc) {
            close_loops_for_depth(p, core, cs->stack_depth);
            wcet_frame_t frame = cs->stack[--cs->stack_depth];
            uint64_t inclusive = cs->stats.cycles >= frame.start_cycle ? (cs->stats.cycles - frame.start_cycle) : 0u;
            uint64_t self_cycles = inclusive >= frame.child_cycles ? (inclusive - frame.child_cycles) : 0u;
            record_routine(p, core, frame.entry_pc, 0u, 0u, inclusive, self_cycles);
            if (cs->stack_depth > 0u) cs->stack[cs->stack_depth - 1u].child_cycles += inclusive;
            return;
        }
    }

    /* Explicit return instruction (e.g. top-level or tail-returned function) */
    if (event->insn_class == EMU_INSN_RETURN) {
        close_loops_for_depth(p, core, cs->stack_depth);
        return;
    }

    /* Loop back-edge tracking (include 1-insn hardware loops while excluding idle self-branches) */
    int is_hw_self_loop = (event->next_address == event->address && event->insn_class != EMU_INSN_BRANCH &&
                           event->insn_class != EMU_INSN_COND_BRANCH && event->insn_class != EMU_INSN_INDIRECT_BRANCH);
    if (event->next_address < event->address || is_hw_self_loop) {
        for (uint32_t i = 0; i < p->loop_count; ++i) {
            wcet_loop_slot_t *slot = &p->loops[i];
            if (slot->pub.core == core && slot->pub.branch_pc == event->address && slot->pub.target_pc == event->next_address) {
                if (slot->active_iters == 0u) slot->active_depth = cs->stack_depth;
                slot->active_iters++;
                return;
            }
        }
        if (p->loop_count < EMU_WCET_MAX_LOOPS) {
            wcet_loop_slot_t *slot = &p->loops[p->loop_count++];
            memset(slot, 0, sizeof(*slot));
            slot->pub.branch_pc = event->address;
            slot->pub.target_pc = event->next_address;
            slot->pub.core = core;
            slot->active_iters = 1u;
            slot->active_depth = cs->stack_depth;
        }
    } else if (event->next_address > event->address) {
        for (uint32_t i = 0; i < p->loop_count; ++i) {
            wcet_loop_slot_t *slot = &p->loops[i];
            if (slot->pub.core == core && slot->pub.branch_pc == event->address && slot->active_iters > 0u) {
                close_loop(slot, slot->active_iters + 1u);
                return;
            }
        }
    }
}

uint32_t emu_wcet_routine_count(const emu_wcet_profiler_t *p) { return p ? p->routine_count : 0u; }

uint64_t emu_wcet_overflow_count(const emu_wcet_profiler_t *p) { return p ? p->overflow_count : 0u; }

emu_result_t emu_wcet_routine_info(const emu_wcet_profiler_t *p, uint32_t index, emu_wcet_routine_t *out) {
    if (!p || !out || index >= p->routine_count) return EMU_INVALID;
    *out = p->routines[index];
    return EMU_OK;
}

uint32_t emu_wcet_loop_count(const emu_wcet_profiler_t *p) { return p ? p->loop_count : 0u; }

emu_result_t emu_wcet_loop_info(const emu_wcet_profiler_t *p, uint32_t index, emu_wcet_loop_t *out) {
    if (!p || !out || index >= p->loop_count) return EMU_INVALID;
    *out = p->loops[index].pub;
    return EMU_OK;
}

uint32_t emu_wcet_edge_count(const emu_wcet_profiler_t *p) { return p ? p->edge_count : 0u; }

emu_result_t emu_wcet_edge_info(const emu_wcet_profiler_t *p, uint32_t index, emu_wcet_edge_t *out) {
    if (!p || !out || index >= p->edge_count) return EMU_INVALID;
    *out = p->edges[index];
    return EMU_OK;
}

uint32_t emu_wcet_isr_callee_count(const emu_wcet_profiler_t *p) { return p ? p->isr_callee_count : 0u; }

emu_result_t emu_wcet_isr_callee_info(const emu_wcet_profiler_t *p, uint32_t index, emu_wcet_isr_callee_t *out) {
    if (!p || !out || index >= p->isr_callee_count) return EMU_INVALID;
    *out = p->isr_callees[index];
    return EMU_OK;
}

emu_result_t emu_wcet_core_stats(const emu_wcet_profiler_t *p, uint32_t core, emu_wcet_core_stats_t *out) {
    if (!p || !out || core >= EMU_WCET_MAX_CORES) return EMU_INVALID;
    *out = p->cores[core].stats;
    return EMU_OK;
}

uint64_t emu_wcet_routine_field(const emu_wcet_profiler_t *p, uint32_t index, uint32_t field) {
    if (!p || index >= p->routine_count) return 0u;
    const emu_wcet_routine_t *r = &p->routines[index];
    switch (field) {
        case 0: return r->entry_pc;
        case 1: return r->calls;
        case 2: return r->min_cycles;
        case 3: return r->max_cycles;
        case 4: return r->max_self_cycles;
        case 5: return r->total_cycles;
        case 6: return r->exception_num;
        case 7: return r->core;
        case 8: return r->is_isr;
        default: return 0u;
    }
}

uint64_t emu_wcet_loop_field(const emu_wcet_profiler_t *p, uint32_t index, uint32_t field) {
    if (!p || index >= p->loop_count) return 0u;
    const emu_wcet_loop_t *l = &p->loops[index].pub;
    switch (field) {
        case 0: return l->branch_pc;
        case 1: return l->target_pc;
        case 2: return l->executions;
        case 3: return l->min_iters;
        case 4: return l->max_iters;
        case 5: return l->total_iters;
        case 6: return l->core;
        default: return 0u;
    }
}

uint64_t emu_wcet_edge_field(const emu_wcet_profiler_t *p, uint32_t index, uint32_t field) {
    if (!p || index >= p->edge_count) return 0u;
    const emu_wcet_edge_t *e = &p->edges[index];
    switch (field) {
        case 0: return e->src_pc;
        case 1: return e->dst_pc;
        case 2: return e->count;
        case 3: return e->core;
        case 4: return e->is_call;
        default: return 0u;
    }
}

uint64_t emu_wcet_isr_callee_field(const emu_wcet_profiler_t *p, uint32_t index, uint32_t field) {
    if (!p || index >= p->isr_callee_count) return 0u;
    const emu_wcet_isr_callee_t *c = &p->isr_callees[index];
    switch (field) {
        case 0: return c->exception_num;
        case 1: return c->callee_pc;
        case 2: return c->core;
        default: return 0u;
    }
}

uint64_t emu_wcet_core_class_count(const emu_wcet_profiler_t *p, uint32_t core, uint32_t insn_class) {
    if (!p || core >= EMU_WCET_MAX_CORES || insn_class >= EMU_INSN_CLASS_COUNT) return 0u;
    return p->cores[core].stats.classes[insn_class].count;
}

uint64_t emu_wcet_core_class_cycles(const emu_wcet_profiler_t *p, uint32_t core, uint32_t insn_class) {
    if (!p || core >= EMU_WCET_MAX_CORES || insn_class >= EMU_INSN_CLASS_COUNT) return 0u;
    return p->cores[core].stats.classes[insn_class].cycles;
}

uint64_t emu_wcet_core_metric(const emu_wcet_profiler_t *p, uint32_t core, uint32_t metric) {
    if (!p || core >= EMU_WCET_MAX_CORES) return 0u;
    const emu_wcet_core_stats_t *s = &p->cores[core].stats;
    switch (metric) {
        case 0: return s->instructions;
        case 1: return s->cycles;
        case 2: return s->mem_ops;
        case 3: return s->interrupts;
        case 4: return s->exceptions;
        case 5: return s->interrupt_cycles;
        default: return 0u;
    }
}
