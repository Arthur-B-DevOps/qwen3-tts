#pragma once
#include <windows.h>
#include <io.h>
#include <stdint.h>
#include <errno.h>
#define PROT_READ 1
#define MAP_PRIVATE 2
#define MAP_FAILED ((void *)-1)
#define POSIX_MADV_DONTNEED 0
#define POSIX_FADV_DONTNEED 0
static inline int posix_madvise(void *p, size_t length, int action) {
    (void)p; (void)length; (void)action; return 0;
}
static inline int posix_fadvise(int fd, int64_t offset, int64_t size, int action) {
    (void)fd; (void)offset; (void)size; (void)action; return 0;
}
static inline void *mmap(void *addr, size_t length, int prot, int flags, int fd, int64_t offset) {
    (void)addr; (void)prot; (void)flags;
    HANDLE source = (HANDLE)_get_osfhandle(fd);
    HANDLE mapping = CreateFileMappingW(source, NULL, PAGE_READONLY, 0, 0, NULL);
    if (!mapping) { errno = EIO; return MAP_FAILED; }
    void *view = MapViewOfFile(mapping, FILE_MAP_READ, (DWORD)((uint64_t)offset >> 32), (DWORD)offset, length);
    CloseHandle(mapping);
    if (!view) { errno = EIO; return MAP_FAILED; }
    return view;
}
static inline int munmap(void *addr, size_t len) {
    (void)len; return UnmapViewOfFile(addr) ? 0 : -1;
}
