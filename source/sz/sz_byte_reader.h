#pragma once

#include <assert.h>

#include "sz/span.h"
#include "sz/sz_result.h"
#include "sz/sz_types.h"

typedef enum {
    SZ_READER_ERR_EOF,
    SZ_READER_ERR_INVALID_OFFSET,
    SZ_READER_ERR_INVALID_ARGUMENT,
    SZ_READER_ERR_INVALID_ENCODING,
    SZ_READER_ERR_OVERFLOW,
    SZ_READER_ERR_MISALIGNED,
    SZ_READER_ERR_UNTERMINATED,
} sz_reader_error;

typedef struct sz_reader {
    sz_span span; /* ptr + len */
    usize pos;    /* current pos */
} sz_reader;

typedef struct sz_reader sz_reader;

static_assert(sizeof(sz_reader) == 24);

sz_define_result(sz_reader_u8_result, u8, sz_reader_error);
sz_define_result(sz_reader_u16_result, u16, sz_reader_error);
sz_define_result(sz_reader_u32_result, u32, sz_reader_error);
sz_define_result(sz_reader_u64_result, u64, sz_reader_error);

sz_define_result(sz_reader_i8_result, i8, sz_reader_error);
sz_define_result(sz_reader_i16_result, i16, sz_reader_error);
sz_define_result(sz_reader_i32_result, i32, sz_reader_error);
sz_define_result(sz_reader_i64_result, i64, sz_reader_error);

sz_define_result(sz_reader_f32_result, float, sz_reader_error);
sz_define_result(sz_reader_f64_result, double, sz_reader_error);

sz_no_discard static inline sz_reader sz_reader_init(sz_span span) {
    return (sz_reader){.span = span, .pos = 0};
}

sz_no_discard static inline sz_reader sz_reader_init_from_bytes(const u8 *ptr, usize len) {
    return (sz_reader){
        .span = sz_span_make(ptr, len),
        .pos = 0,
    };
}

/*
 store ptr, len and pos total of 24-bytes in x86-64
 initial API functions:
 1. sz_reader_init - Initialize from memory or span
 2. sz_reader_tell - Current position
 3. sz_reader_seek - Set absolute position
 4. sz_reader_skip - Advance by N bytes
 5. sz_reader_remaining - Number of unread bytes
 6. sz_reader_reset - Reset position to zero
 7. sz_reader_eof - Whether the buffer is exhausted
 8. sz_reader_can_read - Check availability without consuming
 9. sz_reader_read_u8 - Consume one byte
 10. sz_reader_read_u16_le - read little endian integer
 11. sz_reader_read_u16_be - read big endian integer
 12. sz_reader_read_u32_le - read little endian integer
 13. sz_reader_read_u32_be - read big endian integer
 14. sz_reader_read_u64_le - read little endian integer
 15. sz_reader_read_u64_be - read big endian integer
 16. sz_reader_peek        - Inspect without advancing
 17. sz_reader_read_bytes  - Return a zero-copy sz_span
 18. sz_reader_subreader   - Create a bounded child reader
 */
