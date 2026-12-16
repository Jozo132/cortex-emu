/* SPDX-License-Identifier: MIT */
#include "rp2350_device.h"
#include <string.h>

static void sio_reset(void *context) {
    rp2350_device_t *d = context;
    memset(d->rp2350_fifo_head, 0, sizeof(d->rp2350_fifo_head));
    memset(d->rp2350_fifo_count, 0, sizeof(d->rp2350_fifo_count));
    memset(d->rp2350_fifo_errors, 0, sizeof(d->rp2350_fifo_errors));
    d->rp2350_spinlocks = 0;
}
/* Machine snapshots are bound to the creating instance and build. */
static emu_result_t sio_save(const void *context, void *buffer, size_t *size) {
    if (!context || !size) return EMU_INVALID;
    if (!buffer) {
        *size = sizeof(rp2350_device_t);
        return EMU_OK;
    }
    if (*size != sizeof(rp2350_device_t)) return EMU_INVALID;
    memcpy(buffer, context, *size);
    return EMU_OK;
}
static emu_result_t sio_restore(void *context, const void *buffer, size_t size) {
    if (!context || !buffer || size != sizeof(rp2350_device_t)) return EMU_INVALID;
    memcpy(context, buffer, size);
    return EMU_OK;
}
const emu_device_ops_t rp2350_sio_ops = {rp2350_sio_access, sio_reset, NULL, sio_save, sio_restore};

emu_result_t rp2350_sio_access(void *context, uint32_t core, emu_access_t op, uint64_t address, unsigned width, uint64_t *value) {
    rp2350_device_t *d = context;
    if (!d || !value || core > 1 || width != 4 || op == EMU_FETCH) return EMU_INVALID;
    if (op == EMU_READ) {
        if (address == 0xd0000000u)
            *value = core;
        else if (address == 0xd0000010u)
            *value = d->rp2350_gpio_out;
        else if (address == 0xd0000030u)
            *value = d->rp2350_gpio_oe;
        else if (address == 0xd0000050u)
            *value = d->rp2350_fifo_errors[core] | (d->rp2350_fifo_count[core] ? 1u : 0u) | (d->rp2350_fifo_count[core ^ 1u] < 8 ? 2u : 0u);
        else if (address == 0xd0000058u) {
            if (!d->rp2350_fifo_count[core]) {
                d->rp2350_fifo_errors[core] |= 8u;
                *value = 0;
            } else {
                uint32_t head = d->rp2350_fifo_head[core];
                d->rp2350_fifo_head[core] = (head + 1u) & 7u;
                --d->rp2350_fifo_count[core];
                *value = d->rp2350_fifo[core][head];
            }
        } else if (address == 0xd000005cu)
            *value = d->rp2350_spinlocks;
        else if (address >= 0xd0000100u && address < 0xd0000180u && !(address & 3u)) {
            uint32_t lock = 1u << ((address - 0xd0000100u) >> 2);
            *value = d->rp2350_spinlocks & lock ? 0 : lock;
            d->rp2350_spinlocks |= lock;
        } else
            return EMU_UNSUPPORTED;
        return EMU_OK;
    }
    if (op != EMU_WRITE) return EMU_INVALID;
    if (address == 0xd0000050u)
        d->rp2350_fifo_errors[core] &= ~((uint32_t)*value & 12u);
    else if (address == 0xd0000054u) {
        uint32_t peer = core ^ 1u, count = d->rp2350_fifo_count[peer];
        if (count == 8u)
            d->rp2350_fifo_errors[core] |= 4u;
        else {
            d->rp2350_fifo[peer][(d->rp2350_fifo_head[peer] + count) & 7u] = (uint32_t)*value;
            ++d->rp2350_fifo_count[peer];
        }
    } else if (address >= 0xd0000100u && address < 0xd0000180u && !(address & 3u))
        d->rp2350_spinlocks &= ~(1u << ((address - 0xd0000100u) >> 2));
    else
        return EMU_UNSUPPORTED;
    return EMU_OK;
}
