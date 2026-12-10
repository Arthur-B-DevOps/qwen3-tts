#pragma once
#include <windows.h>
#include <io.h>
#include <process.h>
#include <fcntl.h>
#include <stdint.h>
#include <limits.h>
#include <errno.h>
#include <sys/types.h>
#ifndef _SSIZE_T_DEFINED
#define _SSIZE_T_DEFINED
typedef intptr_t ssize_t;
#endif
#define close _close
#define fileno _fileno
#define unlink _unlink
#define getpid _getpid
#define read _read
#define write _write
#define access(path, mode) _access((path), (mode))
#define F_OK 0
#define R_OK 4
#define open(path, flags, ...) _open(path, (flags) | _O_BINARY, ##__VA_ARGS__)
#define _SC_PAGESIZE 1
#define _SC_NPROCESSORS_ONLN 2
static inline long sysconf(int name) {
    SYSTEM_INFO info;
    GetSystemInfo(&info);
    return name == _SC_PAGESIZE ? info.dwPageSize : (long)info.dwNumberOfProcessors;
}
static inline ssize_t pread(int fd, void *buf, size_t count, int64_t offset) {
    HANDLE file = (HANDLE)_get_osfhandle(fd);
    if (file == INVALID_HANDLE_VALUE) { errno = EBADF; return -1; }
    OVERLAPPED ov = {0};
    ov.Offset = (DWORD)(uint64_t)offset;
    ov.OffsetHigh = (DWORD)((uint64_t)offset >> 32);
    DWORD got;
    if (ReadFile(file, buf, count > INT_MAX ? INT_MAX : (DWORD)count, &got, &ov)) return got;
    if (GetLastError() == ERROR_HANDLE_EOF) return 0;
    errno = EIO;
    return -1;
}
