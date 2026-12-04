#pragma once

#include <assert.h>
#include <endian.h>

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
    SZ_READER_ERR_INVALID_MEMORY,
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

sz_define_result(sz_reader_span_result, sz_span, sz_reader_error);

sz_no_discard static inline sz_reader sz_reader_init(sz_span span) {
    return (sz_reader){.span = span, .pos = 0};
}

sz_no_discard static inline sz_reader sz_reader_init_from_bytes(const u8 *ptr, usize len) {
    return (sz_reader){
        .span = sz_span_make(ptr, len),
        .pos = 0,
    };
}

static __always_inline usize sz_reader_tell(const sz_reader *self) {
    return self->pos;
}

static __always_inline void sz_reader_reset(sz_reader *self) {
    self->pos = 0;
}

static __always_inline bool sz_reader_eof(const sz_reader *self) {
    return self->pos == self->span.len;
}

static __always_inline usize sz_reader_remaining(const sz_reader *self) {
    return self->span.len - self->pos;
}

static inline bool sz_reader_seek(sz_reader *self, usize n) {
    if (n > self->span.len - self->pos)
        return false;
    self->pos += n;
    return true;
}

static __always_inline bool sz_reader_can_read(const sz_reader *self, usize n) {
    return n <= (self->span.len - self->pos);
}

static inline sz_reader_u8_result sz_reader_read_u8(sz_reader *self) {
    const u8 *byte = sz_span_at(self->span, self->pos);

    if (byte == nullptr)
        return sz_err(sz_reader_u8_result, SZ_READER_ERR_INVALID_MEMORY);

    self->pos += 1;
    return sz_ok(sz_reader_u8_result, *byte);
}

static inline sz_reader_u16_result sz_reader_read_u16_le(sz_reader *self) {
    u16 word;
    if (!sz_reader_can_read(self, sizeof word))
        return sz_err(sz_reader_u16_result, SZ_READER_ERR_EOF);

    __builtin_memcpy(&word, &self->span.ptr[self->pos], sizeof word);
    self->pos += sizeof word;

    return sz_ok(sz_reader_u16_result, le16toh(word));
}

static inline sz_reader_u16_result sz_reader_read_u16_be(sz_reader *self) {
    u16 word;
    if (!sz_reader_can_read(self, sizeof word))
        return sz_err(sz_reader_u16_result, SZ_READER_ERR_EOF);

    __builtin_memcpy(&word, &self->span.ptr[self->pos], sizeof word);
    self->pos += sizeof word;

    return sz_ok(sz_reader_u16_result, be16toh(word));
}

static inline sz_reader_u32_result sz_reader_read_u32_le(sz_reader *self) {
    u32 dword;
    if (!sz_reader_can_read(self, sizeof dword))
        return sz_err(sz_reader_u32_result, SZ_READER_ERR_EOF);

    __builtin_memcpy(&dword, &self->span.ptr[self->pos], sizeof dword);
    self->pos += sizeof dword;

    return sz_ok(sz_reader_u32_result, le32toh(dword));
}

static inline sz_reader_u32_result sz_reader_read_u32_be(sz_reader *self) {
    u32 dword;
    if (!sz_reader_can_read(self, sizeof dword))
        return sz_err(sz_reader_u32_result, SZ_READER_ERR_EOF);

    __builtin_memcpy(&dword, &self->span.ptr[self->pos], sizeof dword);
    self->pos += sizeof dword;

    return sz_ok(sz_reader_u32_result, be32toh(dword));
}

static inline sz_reader_u64_result sz_reader_read_u64_le(sz_reader *self) {
    u64 qword;
    if (!sz_reader_can_read(self, sizeof qword))
        return sz_err(sz_reader_u64_result, SZ_READER_ERR_EOF);

    __builtin_memcpy(&qword, &self->span.ptr[self->pos], sizeof qword);
    self->pos += sizeof qword;

    return sz_ok(sz_reader_u64_result, le64toh(qword));
}

static inline sz_reader_u64_result sz_reader_read_u64_be(sz_reader *self) {
    u64 qword;
    if (!sz_reader_can_read(self, sizeof qword))
        return sz_err(sz_reader_u64_result, SZ_READER_ERR_EOF);

    __builtin_memcpy(&qword, &self->span.ptr[self->pos], sizeof qword);
    self->pos += sizeof qword;

    return sz_ok(sz_reader_u64_result, be64toh(qword));
}

static inline sz_reader_span_result sz_reader_peek(const sz_reader *self, const usize n) {
    sz_span span = sz_span_subspan(self->span, self->pos, n);
    if (sz_span_is_null(span))
        return sz_err(sz_reader_span_result, SZ_READER_ERR_EOF);
    return sz_ok(sz_reader_span_result, span);
}

static inline sz_reader_span_result sz_reader_read_bytes(sz_reader *self, const usize n) {
    sz_span span = sz_try(sz_reader_span_result, sz_reader_peek(self, n));
    self->pos += n;
    return sz_ok(sz_reader_span_result, span);
}

[[clang::unavailable("unimplemented")]] static inline void
sz_reader_subreader(const sz_reader *self, const usize n) {}
