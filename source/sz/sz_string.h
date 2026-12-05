#pragma once

#include <assert.h>
#include <stdio.h>

#include "h264/h264.h"
#include "sz/common.h"
#if !defined(__GNUC__) && !defined(__clang__)
#error "sz: requires GCC or Clang"
#endif

#include <stdlib.h>
#include <string.h>

#include "sz/sz_result.h"
#include "sz/sz_types.h"

/*
 problem:
  C strings are weird null terminator no len info etc
  so I wanna write my own "fancy" version while preserving compatibility with C strings.

  so what exactly is a String at low level ?

  it just contigious bytes of blob it's meaning comes from "ASCII"
  consider this for example:

  0x1000: 0x41, 0x1001: 0x70, 0x1002: 0x70, 0x1003: 6C, 0x1004: 65
  in memory 0x656C707041 (little-endian)

  but Ascii gives this a meaning where

  41 -> A, 70 -> p -> 70 -> p -> 108 -> l -> 101 -> e
  Apple

  without ascii its just digits

  valid ascii digits are 0 <= x <= 127

  how do we track length of the string ?
  well in C it uses "null terminator" which is "\0" most of the
  C stdlib functions read until it hits "\0" printf also btw but what if
  there is no "\0" then it will keep reading until it access out of bound memory
  or crashes its UB

  I don't want \0 in my sz_string well for core type instead I wanna track
  length using len field and for compatibility I will provide c_str method
  which will just slap \0 after len.

  so how will I store those bytes ?
  well I can't use stack cause String can live longer its not tied to any function call
  I wanna return string, I wanna pass string around and etc
  so ofcourse, we know the answer heap, I am gonna use that.

  so how does it looks like:

  well consider we used some allocator called `k` and we allocated space of capacity

  let capacity = n, let allocator result = base (which is starting address in heap)

  we have:

  sz_string {
    data --------| = base
    capacity     | = n
    len          | = 0 <= len < capacity
  }              |
   --------------|
   ↓
   ______________________________________________________
   |                                                    |
   |____________________________________________________|
   ^                                                   ^
    base                                                capacity

    usable region = [base, capacity)

    now let's say we stored k bytes (represented as ascii)

    where k < cpapacity (this is a core invariant)

    data:     ptr to the first byte
    capacity: number of bytes I can have without reallocation
    len:      number of elements

    rem. space = capacity - len

    enitre allocation: [b, b + capacity)
    entire len:        [b, b + len)
    remaining storage: [b + len, b + capacity)

    what if we run out of space i.e. len == capacity
    well then we must reallocate existing bytes into a new storage
    which is bigger

    let [b, capacity) be the initial capacity
    let [capacity, n_c) be the new capacity

    then new region = [b', n_c)
    we have to copy all the bytes from [b, len) there

  Requirements:
  - Must work with functions that accepts C strings

 */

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

//
// static inline sz_string_error sz_string_front(const sz_string *s, char *out);
//
// static inline sz_string_error sz_string_back(const sz_string *s, char *out);
//
// static inline sz_string_error sz_string_set(sz_string *s, usize index, char c);

// =========================== Modification APIs ===================
// push, pop, append, prepend, insert, remove, replace, assign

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
