#pragma once
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <winsock2.h>
#include <windows.h>
#include <stdlib.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <time.h>
#include <sys/stat.h>
#include <process.h>
#include <errno.h>
#include <malloc.h>
#ifndef S_ISREG
#define S_ISREG(mode) (((mode) & _S_IFMT) == _S_IFREG)
#endif
#ifndef S_ISDIR
#define S_ISDIR(mode) (((mode) & _S_IFMT) == _S_IFDIR)
#endif
#define stat _stat64
#define fstat _fstat64
#ifndef O_CLOEXEC
#define O_CLOEXEC 0
#endif
#define strdup qwen_win_strdup
#define strcasecmp _stricmp
#define strncasecmp _strnicmp
#define getpid _getpid
#ifndef __MINGW32__
typedef int pid_t;
#endif
#define strtok_r strtok_s
static inline void *qwen_win_malloc(size_t n) { return _aligned_malloc(n ? n : 1, 64); }
static inline void *qwen_win_realloc(void *p, size_t n) {
    if (!n) { _aligned_free(p); return NULL; }
    return _aligned_realloc(p, n, 64);
}
static inline void *qwen_win_calloc(size_t n, size_t s) {
    if (s && n > SIZE_MAX / s) return NULL;
    size_t len = n * s;
    void *p = qwen_win_malloc(len);
    if (p) memset(p, 0, len);
    return p;
}
static inline char *qwen_win_strdup(const char *s) {
    size_t n = strlen(s) + 1;
    char *p = qwen_win_malloc(n);
    if (p) memcpy(p, s, n);
    return p;
}
static inline int posix_memalign(void **out, size_t a, size_t n) {
    *out = _aligned_malloc(n ? n : 1, a);
    return *out ? 0 : ENOMEM;
}
#ifndef CLOCK_MONOTONIC
#define CLOCK_MONOTONIC 1
#define CLOCK_THREAD_CPUTIME_ID 2
#endif
static inline int qwen_win_clock_gettime(int kind, struct timespec *ts) {
    if (kind == CLOCK_THREAD_CPUTIME_ID) {
        FILETIME c, e, k, u;
        if (!GetThreadTimes(GetCurrentThread(), &c, &e, &k, &u)) return -1;
        uint64_t ticks = (((uint64_t)k.dwHighDateTime << 32) | k.dwLowDateTime)
                       + (((uint64_t)u.dwHighDateTime << 32) | u.dwLowDateTime);
        ts->tv_sec = (time_t)(ticks / 10000000);
        ts->tv_nsec = (long)(ticks % 10000000 * 100);
        return 0;
    }
    LARGE_INTEGER tick, hz;
    QueryPerformanceCounter(&tick);
    QueryPerformanceFrequency(&hz);
    ts->tv_sec = (time_t)(tick.QuadPart / hz.QuadPart);
    ts->tv_nsec = (long)((tick.QuadPart % hz.QuadPart) * 1000000000 / hz.QuadPart);
    return 0;
}
static inline int qwen_win_nanosleep(const struct timespec *ts, struct timespec *remain) {
    (void)remain;
    Sleep((DWORD)(ts->tv_sec * 1000 + (ts->tv_nsec + 999999) / 1000000));
    return 0;
}
static inline struct tm *qwen_gmtime_r(const time_t *time, struct tm *out) { return gmtime_s(out, time) ? NULL : out; }
#define gmtime_r qwen_gmtime_r
#ifdef _MSC_VER
#include <intrin.h>
/* This research binary is built for AVX2. Query the OS AVX state instead
 * of importing the GCC feature cache ABI under clang-cl. */
static inline int qwen_win_cpu_supports(const char *feature) {
    if (!strcmp(feature, "avx2")) return IsProcessorFeaturePresent(PF_AVX2_INSTRUCTIONS_AVAILABLE);
    if (!strcmp(feature, "avx")) return IsProcessorFeaturePresent(PF_AVX_INSTRUCTIONS_AVAILABLE);
    if (!strcmp(feature, "fma") && IsProcessorFeaturePresent(PF_AVX_INSTRUCTIONS_AVAILABLE)) {
        int info[4];
        __cpuid(info, 1);
        return !!(info[2] & (1 << 12));
    }
    return 0;
}
#define __builtin_cpu_init() ((void)0)
#define __builtin_cpu_supports(feature) qwen_win_cpu_supports(feature)
#endif
#define clock_gettime qwen_win_clock_gettime
#define nanosleep qwen_win_nanosleep
#define malloc qwen_win_malloc
#define realloc qwen_win_realloc
#define calloc qwen_win_calloc
#define free _aligned_free
#define aligned_alloc(alignment, size) _aligned_malloc((size), (alignment))
#define ftello _ftelli64
#define fseeko _fseeki64
