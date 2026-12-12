#pragma once

#if !defined(__GNUC__) && !defined(__clang__)
#error "sz: requires GCC or Clang"
#endif

#include <stdlib.h>

#define sz_define_result(name, T, E)                                                                                   \
  typedef struct                                                                                                       \
  {                                                                                                                    \
    bool ok;                                                                                                           \
    union                                                                                                              \
    {                                                                                                                  \
      T data;                                                                                                          \
      E error;                                                                                                         \
    };                                                                                                                 \
  } name

#define sz_ok(R, ...) ((R){.ok = true, .data = __VA_ARGS__})
#define sz_err(R, ...) ((R){.ok = false, .error = __VA_ARGS__})

#define sz_is_ok(r) ((r).ok)
#define sz_is_err(r) (!(r).ok)

#define sz_value(r) ((r).data)
#define sz_error(r) ((r).error)

#define sz_unwrap(r)                                                                                                   \
  __extension__({                                                                                                      \
    auto sz_r_ = (r);                                                                                                  \
    if(!sz_r_.ok)                                                                                                      \
      abort();                                                                                                         \
    sz_r_.data;                                                                                                        \
  })

#define sz_unwrap_err(r)                                                                                               \
  __extension__({                                                                                                      \
    auto sz_r_ = (r);                                                                                                  \
    if(sz_r_.ok)                                                                                                       \
      abort();                                                                                                         \
    sz_r_.error;                                                                                                       \
  })

#define sz_unwrap_or(r, fallback)                                                                                      \
  __extension__({                                                                                                      \
    auto sz_r_ = (r);                                                                                                  \
    sz_r_.ok ? sz_r_.data : (fallback);                                                                                \
  })

#define sz_try(R, expr)                                                                                                \
  __extension__({                                                                                                      \
    __auto_type sz_r_ = (expr);                                                                                        \
    if(__builtin_expect(!sz_r_.ok, 0))                                                                                 \
      return sz_err(R, sz_r_.error);                                                                                   \
    sz_r_.data;                                                                                                        \
  })

#define sz_try_same(expr)                                                                                              \
  __extension__({                                                                                                      \
    auto sz_r_ = (expr);                                                                                               \
    if(!sz_r_.ok)                                                                                                      \
      return sz_r_;                                                                                                    \
    sz_r_.data;                                                                                                        \
  })

#define sz_map(R, expr, fn)                                                                                            \
  __extension__({                                                                                                      \
    auto sz_r_ = (expr);                                                                                               \
    sz_r_.ok ? sz_ok(R, (fn)(sz_r_.data)) : sz_err(R, sz_r_.error);                                                    \
  })

#define sz_map_err(R, expr, fn)                                                                                        \
  __extension__({                                                                                                      \
    auto sz_r_ = (expr);                                                                                               \
    sz_r_.ok ? sz_ok(R, sz_r_.data) : sz_err(R, (fn)(sz_r_.error));                                                    \
  })

#define sz_and_then(R, expr, fn)                                                                                       \
  __extension__({                                                                                                      \
    auto sz_r_ = (expr);                                                                                               \
    sz_r_.ok ? (fn)(sz_r_.data) : sz_err(R, sz_r_.error);                                                              \
  })

#define sz_try_assign(R, dst, expr)                                                                                    \
  do                                                                                                                   \
  {                                                                                                                    \
    auto sz_r_ = (expr);                                                                                               \
    if(!sz_r_.ok)                                                                                                      \
      return sz_err(R, sz_r_.error);                                                                                   \
    (dst) = sz_r_.data;                                                                                                \
  } while(0)

#define sz_try_cleanup(R, expr, ...)                                                                                   \
  __extension__({                                                                                                      \
    auto sz_r_ = (expr);                                                                                               \
    if(!sz_r_.ok)                                                                                                      \
    {                                                                                                                  \
      __VA_ARGS__;                                                                                                     \
      return sz_err(R, sz_r_.error);                                                                                   \
    }                                                                                                                  \
    sz_r_.data;                                                                                                        \
  })

/*
 examples:

 typedef enum {
     SZ_ERR_OUT_OF_MEMORY,
     SZ_ERR_INVALID_ARGUMENT,
     SZ_ERR_IO,
 } SzError;

 sz_define_result(AllocResult, void *, SzError);

 AllocResult sz_alloc(size_t size)
 {
     if (size == 0)
         return sz_err(AllocResult, SZ_ERR_INVALID_ARGUMENT);

     void *ptr = malloc(size);

     if (!ptr)
         return sz_err(AllocResult, SZ_ERR_OUT_OF_MEMORY);

     return sz_ok(AllocResult, ptr);
 }

 typedef struct {
     void   *data;
     size_t  size;
 } Buffer;

 sz_define_result(BufferResult, Buffer, SzError);

 BufferResult buffer_create(size_t size)
 {
     void *ptr = sz_try(BufferResult, sz_alloc(size));

     return sz_ok(BufferResult, {
         .data = ptr,
         .size = size,
     });
 }

 sz_try automatically converts AllocResult into BufferResult on the error path, despite their
 different success types.

 Handling errors explicitly
 BufferResult result = buffer_create(4096);

 if (sz_is_err(result)) {
     switch (sz_error(result)) {
         case SZ_ERR_OUT_OF_MEMORY:
             fprintf(stderr, "Allocation failed\n");
             break;

         case SZ_ERR_INVALID_ARGUMENT:
             fprintf(stderr, "Invalid buffer size\n");
             break;

         default:
             break;
     }

     return EXIT_FAILURE;
 }

 Buffer buffer = sz_value(result);

 memset(buffer.data, 0, buffer.size);
 free(buffer.data);

 example 3: parsing intergers with fallback values
 #include <errno.h>
 #include <limits.h>

 sz_define_result(IntResult, int, SzError);

 IntResult parse_int(const char *str)
 {
     char *end;
     errno = 0;

     long value = strtol(str, &end, 10);

     if (end == str || *end != '\0' ||
         errno == ERANGE ||
         value < INT_MIN || value > INT_MAX)
     {
         return sz_err(IntResult, SZ_ERR_INVALID_ARGUMENT);
     }

     return sz_ok(IntResult, (int)value);
 }

 int a = sz_unwrap(parse_int("1024"));          // 1024
 int b = sz_unwrap_or(parse_int("invalid"), 0); // 0
 int c = sz_unwrap_or(parse_int("256"), 128);   // 256

 int d = sz_unwrap(parse_int("invalid"));       // abort()

 const char *env = getenv("THREAD_COUNT");

 int thread_count = env
     ? sz_unwrap_or(parse_int(env), 8)
     : 8;

example 4: Chaining operations with sz_try
IntResult checked_div(int a, int b)
{
    if (b == 0 || (a == INT_MIN && b == -1))
        return sz_err(IntResult, SZ_ERR_INVALID_ARGUMENT);

    return sz_ok(IntResult, a / b);
}

IntResult calculate(const char *lhs, const char *rhs)
{
    int a = sz_try(IntResult, parse_int(lhs));
    int b = sz_try(IntResult, parse_int(rhs));
    int c = sz_try(IntResult, checked_div(a, b));

    return sz_ok(IntResult, c);
}

example 5: Transforming successful results with sz_map

sz_define_result(FloatResult, float, SzError);

float int_to_float(int value)
{
    return (float)value;
}

FloatResult result = sz_map(
    FloatResult,
    parse_int("42"),
    int_to_float
);

float value = sz_unwrap(result); // 42.0f

example 6: Chaining fallible operations with sz_and_then
IntResult validate_port(int port)
{
    if (port < 1 || port > 65535)
        return sz_err(IntResult, SZ_ERR_INVALID_ARGUMENT);

    return sz_ok(IntResult, port);
}

IntResult parse_port(const char *str)
{
    return sz_and_then(
        IntResult,
        parse_int(str),
        validate_port
    );
}

cleanup:
Buffer buffer = sz_try_cleanup(
    BufferResult,
    buffer_create(size),
    fclose(file)
);

 */
