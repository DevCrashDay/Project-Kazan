// Import thunk table for the arm64 host.
//
// Each guest import gets a slot of ARM code `bx lr`; a code hook at that
// address dispatches to the host function and then the guest's `bx lr`
// returns in the caller's instruction set. That mechanism was validated in
// port64/re/arm32lab/armrun.py; this is its C form.

#ifndef ARMHOST_THUNKS_H
#define ARMHOST_THUNKS_H

#include <stdint.h>

#define THUNK_SLOT 64
#define THUNK_CAPACITY 1024

// ARM (A32) encoding of `bx lr`.
#define ARM_BX_LR 0xE12FFF1Eu

typedef struct {
    char name[48];
    uint32_t addr;      // guest address of the slot
    uint32_t index;     // slot index
    uint8_t is_code;    // 1 when the slot holds a hand-written routine
    // Round 132: host_call resolves a name through ~500 strcmp (hostlibc +
    // generated GLES).  The result is cached here on the first dispatch, so a
    // repeated call costs one load.  fn_state: 0 = not looked up, 1 = fn holds
    // the result (which may be 0 for an unimplemented import).
    uint8_t fn_state;
    uintptr_t fn;
} thunk_entry;

typedef struct {
    uint32_t base;              // first slot address
    uint32_t count;
    thunk_entry entries[THUNK_CAPACITY];
} thunk_table;

// Prepares the table over `region` of `region_size` bytes.
// Returns 0 on success, -1 when the region is too small.
int thunk_init(thunk_table *t, void *region, uint32_t region_size,
               uint32_t base_addr);

// Finds an existing slot for `name`, or creates one holding `bx lr`.
// Returns the guest address, or 0 when the table is full.
uint32_t thunk_get(thunk_table *t, const char *name);

// Registers a slot whose body is `code` (`len` bytes of ARM instructions)
// instead of `bx lr`. Used for imports that must call back into guest code,
// such as pthread_once.
uint32_t thunk_get_code(thunk_table *t, const char *name, const void *code,
                        uint32_t len);

// Looks up a slot by guest address. Returns NULL when the address is not a
// thunk.
thunk_entry *thunk_lookup(thunk_table *t, uint32_t addr);

#endif  // ARMHOST_THUNKS_H
