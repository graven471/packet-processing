#pragma once

#if !defined(__GNUC__) && !defined(__clang__)
#error "sz: requires GCC or Clang"
#endif

#include <assert.h>
#include <stdlib.h>
#include <string.h>

#include "sz/common.h"
#include "sz/sz_result.h"
#include "sz/sz_types.h"

typedef enum {
    SZ_STRING_ERR_OUT_OF_MEMORY,
    SZ_STRING_ERR_INVALID_ARGUMENT,
    SZ_STRING_ERR_INVALID_OFFSET,
    SZ_STRING_ERR_INVALID_RANGE,
    SZ_STRING_ERR_OVERFLOW,
    SZ_STRING_ERR_EMPTY,
    SZ_STRING_ERR_INSUFFICIENT_CAPACITY,
    SZ_STRING_ERR_FORMAT,
} sz_string_error;

typedef struct sz_string {
    char *data;
    usize cap;
    usize len;
} sz_string;

sz_define_result(sz_string_result, sz_string, sz_string_error);

static __always_inline bool sz_string_is_empty(const sz_string *self) {
    return self->len == 0;
}

static __always_inline usize sz_string_capacity(const sz_string *self) {
    return self->cap;
}

static __always_inline usize sz_string_len(const sz_string *self) {
    return self->len;
}

sz_no_discard static inline bool sz_string_reserve(sz_string *self, usize additional) {
    usize required;
    // extra one byte for null terminator
    if (__builtin_add_overflow(self->len + 1, additional, &required))
        return false;

    if (required <= self->cap)
        return true;

    usize new_cap;
    if (__builtin_mul_overflow(self->cap, (usize)2, &new_cap))
        new_cap = required;

    // (todo): investigate Declaration shadows a local variable
    new_cap = sz_max(required, sz_max(new_cap, (usize)16));

    char *new_data = realloc(self->data, new_cap);

    if (new_data == nullptr)
        return false;

    self->data = new_data;
    self->cap = new_cap;

    return true;
}

sz_no_discard static __always_inline sz_string sz_string_make(void) {
    return (sz_string){0};
}

sz_no_discard static inline sz_string_result sz_string_with_capacity(const usize cap) {
    sz_string self = {0};

    if (!sz_string_reserve(&self, cap))
        return sz_err(sz_string_result, SZ_STRING_ERR_OUT_OF_MEMORY);

    return sz_ok(sz_string_result, self);
}

sz_no_discard static inline sz_string_result sz_string_from_cstr(const char *cstr) {
    const usize len = strlen(cstr);
    sz_string self = {.cap = 0, .data = nullptr, .len = len};

    if (!sz_string_reserve(&self, len))
        return sz_err(sz_string_result, SZ_STRING_ERR_OUT_OF_MEMORY);

    __builtin_memcpy(self.data, cstr, len);
    return sz_ok(sz_string_result, self);
}

static inline bool sz_string_shrink_to_fit(sz_string *self) {
    assert(self->len < self->cap);

    const usize new_cap = self->len + 1;
    char *new_data = realloc(self->data, new_cap);

    if (new_data == nullptr)
        return false;

    self->data = new_data;
    self->cap = new_cap;

    assert(self->len == self->cap);

    return true;
}

static __always_inline void sz_string_clear(sz_string *self) {
    self->len = 0;
}

static inline void sz_string_c_str(sz_string *self) {
    assert(self->len < self->cap);
    self->data[self->len] = '\0';
}

static __always_inline usize sz_string_available(const sz_string *self) {
    return self->cap - self->len;
}

// ===================== element access =============================
static inline char *sz_string_at(const sz_string *self, usize index) {
    if (index > self->len || sz_string_is_empty(self))
        return nullptr;
    return &self->data[index];
}

static inline char *sz_string_begin(sz_string *self) {
    return sz_string_at(self, 0);
}

static inline char *sz_string_end(sz_string *self) {
    return sz_string_at(self, self->len);
}

static inline bool sz_string_set(sz_string *self, const usize index, const char ch) {
    if (index > self->len)
        return false;
    self->data[index] = ch;
    return true;
}

// =========================== Modification APIs ===================
static __always_inline void sz_string_push(sz_string *self, char ch) {
    if (self->len + 1 >= self->cap)
        return;
    self->data[self->len++] = ch;
}

static __always_inline char sz_string_pop(sz_string *self) {
    if (sz_string_is_empty(self))
        return '\0';
    return self->data[self->len--];
}

static inline void sz_string_free(sz_string *self) {
    free(self->data);
    *self = (sz_string){0};
}
