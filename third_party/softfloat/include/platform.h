#ifndef CORTEX_EMU_SOFTFLOAT_PLATFORM_H
#define CORTEX_EMU_SOFTFLOAT_PLATFORM_H

#if !defined(__BYTE_ORDER__) || __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
#define LITTLEENDIAN 1
#endif

#define SOFTFLOAT_FAST_INT64 1
#define SOFTFLOAT_FAST_DIV64TO32 1
#define INLINE static inline

#if defined(_MSC_VER)
#define THREAD_LOCAL __declspec(thread)
#elif defined(__GNUC__) || defined(__clang__)
#define THREAD_LOCAL __thread
#else
#define THREAD_LOCAL _Thread_local
#endif

#endif