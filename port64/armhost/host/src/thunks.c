// Import thunk table - implementation. See thunks.h.

#include "thunks.h"

static void put32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xff);
    p[1] = (uint8_t)((v >> 8) & 0xff);
    p[2] = (uint8_t)((v >> 16) & 0xff);
    p[3] = (uint8_t)((v >> 24) & 0xff);
}

static int name_equals(const char *a, const char *b) {
    while (*a && *b) {
        if (*a != *b) return 0;
        a++;
        b++;
    }
    return *a == *b;
}

static void name_copy(char *dst, const char *src, uint32_t cap) {
    uint32_t i = 0;
    for (; src[i] && i + 1 < cap; i++) dst[i] = src[i];
    dst[i] = 0;
}

int thunk_init(thunk_table *t, void *region, uint32_t region_size,
               uint32_t base_addr) {
    if (!t || !region) return -1;
    if (region_size < (uint32_t)THUNK_CAPACITY * THUNK_SLOT) return -1;
    t->base = base_addr;
    t->count = 0;
    uint8_t *p = (uint8_t *)region;
    for (uint32_t i = 0; i < THUNK_CAPACITY; i++) {
        put32(p + i * THUNK_SLOT, ARM_BX_LR);
        t->entries[i].name[0] = 0;
        t->entries[i].addr = base_addr + i * THUNK_SLOT;
        t->entries[i].index = i;
        t->entries[i].is_code = 0;
        t->entries[i].fn_state = 0;
        t->entries[i].fn = 0;
    }
    return 0;
}

static thunk_entry *find(thunk_table *t, const char *name) {
    for (uint32_t i = 0; i < t->count; i++) {
        if (name_equals(t->entries[i].name, name)) return &t->entries[i];
    }
    return 0;
}

// Functions that never return. The slot for one of these must not end in
// `bx lr`: the code after such a call site is usually a literal pool, so letting
// the stub return runs the CPU straight into data (that is how Mono ended up at
// `libmono+0x16d18c`, the first word of one of its own pools). The handler still
// runs first - the slot starts with a load that jumps to the sentinel, which is
// where emu_call stops the whole guest call.
static int is_noreturn(const char *name) {
    static const char *names[] = {
        "abort", "exit", "_exit", "_Exit", "exit_group", "pthread_exit",
        "__assert", "__assert2", "__android_log_assert", 0
    };
    for (int i = 0; names[i]; i++)
        if (name_equals(name, names[i])) return 1;
    return 0;
}

uint32_t thunk_get(thunk_table *t, const char *name) {
    if (!t || !name) return 0;
    thunk_entry *e = find(t, name);
    if (e) return e->addr;
    if (t->count >= THUNK_CAPACITY) return 0;
    e = &t->entries[t->count++];
    name_copy(e->name, name, sizeof(e->name));
    e->fn_state = 0;
    e->fn = 0;
    if (is_noreturn(name)) {
        uint32_t *slot = (uint32_t *)(uintptr_t)e->addr;
        slot[0] = 0xE51FF004u;             // ldr pc, [pc, #-4] -> slot[1]
        slot[1] = 0x80010000u;   // EMU_SENTINEL (emu.h); thunks.c stays libc/emu.h free
    }
    return e->addr;
}

uint32_t thunk_get_code(thunk_table *t, const char *name, const void *code,
                        uint32_t len) {
    uint32_t addr = thunk_get(t, name);
    if (!addr || !code || len == 0) return addr;
    if (len > THUNK_SLOT) len = THUNK_SLOT;
    thunk_entry *e = thunk_lookup(t, addr);
    if (!e) return addr;
    e->is_code = 1;
    // The guest heap and the arena share addresses with the host, so the slot
    // can be filled in place. Copy byte-wise to keep this file libc-free.
    uint8_t *dst = (uint8_t *)(uintptr_t)addr;
    const uint8_t *src = (const uint8_t *)code;
    for (uint32_t i = 0; i < len; i++) dst[i] = src[i];
    for (uint32_t i = len; i < THUNK_SLOT; i++) dst[i] = 0;
    return addr;
}

thunk_entry *thunk_lookup(thunk_table *t, uint32_t addr) {
    if (!t) return 0;
    if (addr < t->base) return 0;
    uint32_t idx = (addr - t->base) / THUNK_SLOT;
    if (idx >= t->count) return 0;
    if ((addr - t->base) % THUNK_SLOT != 0) return 0;
    return &t->entries[idx];
}
