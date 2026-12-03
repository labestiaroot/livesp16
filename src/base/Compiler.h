// Compiler specifics, in one place (plan §2 rule 10). Code outside base/os and platform/ uses these macros, never
// __attribute__ or a compiler name check of its own.
#pragma once

#if defined(__GNUC__) || defined(__clang__)
 #define APP_ALWAYS_INLINE inline __attribute__((always_inline))
 #define APP_NOINLINE __attribute__((noinline))
 #define APP_RESTRICT __restrict__
 #define APP_LIKELY(x) __builtin_expect(! ! (x), 1)
 #define APP_UNLIKELY(x) __builtin_expect(! ! (x), 0)
 #define APP_PREFETCH_READ(ptr) __builtin_prefetch((ptr), 0, 3)
 #define APP_HOT __attribute__((hot))
 #define APP_COLD __attribute__((cold))
 #define APP_PRINTF_FORMAT(fmt, args) __attribute__((format(printf, fmt, args)))
#else
 #define APP_PREFETCH_READ(ptr) ((void) (ptr))
 #error "base/Compiler.h: add this compiler (GCC and Clang are supported)"
#endif

// The size of the cache line used to keep producer and consumer data apart (Cortex-A9: 32 bytes; 64 is safe on every
// CPU we build for and is what x86-64 and Cortex-A53/A72 use).
inline constexpr unsigned kCacheLine = 64;

static_assert(sizeof(void*) == 4 || sizeof(void*) == 8, "32- or 64-bit targets only");
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ != __ORDER_LITTLE_ENDIAN__
 #error "little-endian targets only (stock project files and the panel protocol are little-endian)"
#endif
