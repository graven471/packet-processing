#pragma once

#include "sz/sz_types.h"

typedef struct {
    const u8 *data;
    u64 size_bits;
    u64 pos; // current bit position
    bool err;
} bitreader;

static __always_inline void br_init(bitreader *br, const u8 *data, usize size_bytes) {
    br->data = data;
    br->size_bits = (u64)size_bytes * 8;
    br->pos = 0;
    br->err = false;
}

static __always_inline unsigned get_bit(const u8 *data, u64 pos) {
    /*
     * pos >> 3 because pos is bit-position but data is in bytes so, we are doing
     * pos / 8 which is same as pos >> 3 why 8 because 1-byte = 8-bits
     * assuming pos = 19
     * 19 >> 3 = 2
     * data[2]
     * 19 & 7 -> find the bit inside that byte
     * 19 = 00010011
     * 7 = 00000111
     *   --------
     * AND = 00000011 = 3 call it k
     * 7 - (pos & 7) -> convert bit position to MSB-first index
     * 7 - 3 = 4
     * &1u -> isolate the bit
     */
    return (data[pos >> 3] >> (7 - (pos & 7))) & 1u;
}
