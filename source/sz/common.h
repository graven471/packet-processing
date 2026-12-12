#pragma once

#define likely(x) __builtin_expect(!!(x), 1)
#define unlikely(x) __builtin_expect(!!(x), 0)

#define ALIGN_UP(x, align) (((x) + (align) - 1) & ~((uintptr_t)(align) - 1))
#define NEXT_POW2(x) (1UL << (64 - __builtin_clzl((x) - 1)))

__attribute__((always_inline, const)) inline bool is_power_of_two(int n)
{
  return (n > 0) && ((n & (n - 1)) == 0);
}

#define sz_max(a, b)                                                                                                   \
  ({                                                                                                                   \
    __auto_type _sz_a = (a);                                                                                           \
    __auto_type _sz_b = (b);                                                                                           \
    _sz_a > _sz_b ? _sz_a : _sz_b;                                                                                     \
  })

#define sz_min(a, b)                                                                                                   \
  ({                                                                                                                   \
    __auto_type _sz_a = (a);                                                                                           \
    __auto_type _sz_b = (b);                                                                                           \
    _sz_a < _sz_b ? _sz_a : _sz_b;                                                                                     \
  })

#define sz_clamp(x, lo, hi) sz_min(sz_max((x), (lo)), (hi))
