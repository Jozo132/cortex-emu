/*
 * wasm_glue.c — Bare-metal WASM C runtime and module initialization.
 *
 * Provides the minimal C runtime needed for -nostdlib builds:
 *   - Memory functions: memset, memcpy, memmove, memcmp
 *   - Heap allocator:   malloc, calloc, free (coalescing first fit)
 *   - Module init:      initialize() — resets the heap, called from JS
 *
 * initialize() resets the heap and invalidates all outstanding allocations.
 */

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ── Memory functions ─────────────────────────────────────────────────── */

void *memset(void *s, int c, size_t n) {
    unsigned char *p = (unsigned char *)s;
    unsigned char v = (unsigned char)c;
    while (n--) *p++ = v;
    return s;
}

void *memcpy(void *dst, const void *src, size_t n) {
    unsigned char *d = (unsigned char *)dst;
    const unsigned char *s = (const unsigned char *)src;
    while (n--) *d++ = *s++;
    return dst;
}

void *memmove(void *dst, const void *src, size_t n) {
    unsigned char *d = (unsigned char *)dst;
    const unsigned char *s = (const unsigned char *)src;
    if (d < s) {
        while (n--) *d++ = *s++;
    } else {
        d += n;
        s += n;
        while (n--) *--d = *--s;
    }
    return dst;
}

int memcmp(const void *s1, const void *s2, size_t n) {
    const unsigned char *a = (const unsigned char *)s1;
    const unsigned char *b = (const unsigned char *)s2;
    while (n--) {
        if (*a != *b) return (int)*a - (int)*b;
        a++;
        b++;
    }
    return 0;
}

/* ── Reusable heap ─────────────────────────────────────────────────── */
/*
 * initialize() invalidates all outstanding allocations. Individual frees
 * coalesce adjacent blocks and return free tail space to the heap.
 */

#define HEAP_SIZE (12 * 1024 * 1024)
typedef struct {
    size_t size;
    size_t used;
} heap_block_t;
#define BLOCK_HEADER ((sizeof(heap_block_t) + 7u) & ~(size_t)7u)
static unsigned char s_heap[HEAP_SIZE] __attribute__((aligned(8)));
static size_t s_heap_top = 0;

void *malloc(size_t size) {
    if (!size || size > HEAP_SIZE - BLOCK_HEADER - 7u) return 0;
    size_t total = BLOCK_HEADER + ((size + 7u) & ~(size_t)7u);
    for (size_t off = 0; off < s_heap_top;) {
        heap_block_t *block = (heap_block_t *)(s_heap + off);
        if (!block->used && block->size >= total) {
            if (block->size - total >= BLOCK_HEADER + 8u) {
                heap_block_t *tail = (heap_block_t *)(s_heap + off + total);
                tail->size = block->size - total;
                tail->used = 0;
                block->size = total;
            }
            block->used = 1;
            return s_heap + off + BLOCK_HEADER;
        }
        off += block->size;
    }
    if (total > HEAP_SIZE - s_heap_top) return 0;
    heap_block_t *block = (heap_block_t *)(s_heap + s_heap_top);
    block->size = total;
    block->used = 1;
    s_heap_top += total;
    return (unsigned char *)block + BLOCK_HEADER;
}

void *calloc(size_t n, size_t size) {
    if (size && n > HEAP_SIZE / size) return 0;
    size_t total = n * size;
    void *ptr = malloc(total);
    if (ptr) memset(ptr, 0, total);
    return ptr;
}

void free(void *ptr) {
    if (!ptr) return;
    size_t previous = HEAP_SIZE;
    for (size_t off = 0; off < s_heap_top;) {
        heap_block_t *block = (heap_block_t *)(s_heap + off);
        if (s_heap + off + BLOCK_HEADER == ptr) {
            if (!block->used) return;
            block->used = 0;
            size_t next = off + block->size;
            if (next < s_heap_top) {
                heap_block_t *following = (heap_block_t *)(s_heap + next);
                if (!following->used) block->size += following->size;
            }
            if (previous != HEAP_SIZE) {
                heap_block_t *prior = (heap_block_t *)(s_heap + previous);
                if (!prior->used) {
                    prior->size += block->size;
                    off = previous;
                    block = prior;
                }
            }
            if (off + block->size == s_heap_top) s_heap_top = off;
            return;
        }
        previous = off;
        off += block->size;
    }
}

__attribute__((visibility("default"))) void *cortex_emu_image_scratch(size_t size) {
    return size && HEAP_SIZE - s_heap_top >= BLOCK_HEADER && size <= HEAP_SIZE - s_heap_top - BLOCK_HEADER
               ? s_heap + s_heap_top + BLOCK_HEADER
               : 0;
}

/* Invalidates all outstanding allocations. */
__attribute__((visibility("default"))) void initialize(void) { s_heap_top = 0; }

#ifdef __cplusplus
} /* extern "C" */
#endif
