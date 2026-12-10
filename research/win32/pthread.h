#pragma once
#include <windows.h>
#include <stdlib.h>

typedef SRWLOCK pthread_mutex_t;
typedef CONDITION_VARIABLE pthread_cond_t;
typedef HANDLE pthread_t;
#define PTHREAD_MUTEX_INITIALIZER SRWLOCK_INIT
#define PTHREAD_COND_INITIALIZER CONDITION_VARIABLE_INIT

static inline int pthread_mutex_init(pthread_mutex_t *m, const void *a) { (void)a; InitializeSRWLock(m); return 0; }
static inline int pthread_mutex_destroy(pthread_mutex_t *m) { (void)m; return 0; }
static inline int pthread_mutex_lock(pthread_mutex_t *m) { AcquireSRWLockExclusive(m); return 0; }
static inline int pthread_mutex_unlock(pthread_mutex_t *m) { ReleaseSRWLockExclusive(m); return 0; }
static inline int pthread_cond_init(pthread_cond_t *c, const void *a) { (void)a; InitializeConditionVariable(c); return 0; }
static inline int pthread_cond_destroy(pthread_cond_t *c) { (void)c; return 0; }
static inline int pthread_cond_signal(pthread_cond_t *c) { WakeConditionVariable(c); return 0; }
static inline int pthread_cond_broadcast(pthread_cond_t *c) { WakeAllConditionVariable(c); return 0; }
static inline int pthread_cond_wait(pthread_cond_t *c, pthread_mutex_t *m) {
    return SleepConditionVariableSRW(c, m, INFINITE, 0) ? 0 : -1;
}
typedef struct { void *(*fn)(void *); void *arg; } qwen_thread_start;
static DWORD WINAPI qwen_thread_entry(void *arg) {
    qwen_thread_start start = *(qwen_thread_start *)arg;
    free(arg);
    start.fn(start.arg);
    return 0;
}
static inline int pthread_create(pthread_t *thread, const void *attr, void *(*fn)(void *), void *arg) {
    (void)attr;
    qwen_thread_start *start = malloc(sizeof *start);
    if (!start) return -1;
    *start = (qwen_thread_start){fn, arg};
    *thread = CreateThread(NULL, 0, qwen_thread_entry, start, 0, NULL);
    if (!*thread) { free(start); return -1; }
    return 0;
}
static inline int pthread_join(pthread_t thread, void **value) {
    if (WaitForSingleObject(thread, INFINITE) != WAIT_OBJECT_0) return -1;
    if (value) *value = NULL;
    CloseHandle(thread);
    return 0;
}
typedef INIT_ONCE pthread_once_t;
#define PTHREAD_ONCE_INIT INIT_ONCE_STATIC_INIT
static BOOL CALLBACK qwen_once_entry(PINIT_ONCE once, void *arg, void **ctx) {
    (void)once; (void)ctx; (*(void (**)(void))arg)(); return TRUE;
}
static inline int pthread_once(pthread_once_t *once, void (*fn)(void)) {
    return InitOnceExecuteOnce(once, qwen_once_entry, &fn, NULL) ? 0 : -1;
}
static inline uintptr_t pthread_self(void) { return GetCurrentThreadId(); }
