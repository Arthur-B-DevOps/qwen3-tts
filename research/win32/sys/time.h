#pragma once
#include <winsock2.h>
#include <windows.h>
#include <stdint.h>
static inline int qwen_win_gettimeofday(struct timeval *tv, void *tz) {
    (void)tz;
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    uint64_t us = (((uint64_t)ft.dwHighDateTime << 32) | ft.dwLowDateTime) / 10 - UINT64_C(11644473600000000);
    tv->tv_sec = (long)(us / 1000000);
    tv->tv_usec = (long)(us % 1000000);
    return 0;
}
#define gettimeofday qwen_win_gettimeofday
