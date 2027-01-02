// What NVClean/src/kext/accelkeep.cpp needs of the kernel, for record_test.cpp: one file on a drive that several starts see. SPDX-License-Identifier: MIT
#pragma once
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
struct Drive { bool there; char file[4096]; size_t size; int fails; uint32_t writes; bool cut; };       // fails: the error of every open; cut: the power goes before the next write gets there
extern Drive *drive;
struct vfs_context { int unused; };
typedef struct vfs_context *vfs_context_t;
typedef struct Drive *vnode_t;
struct Uio { char *at; size_t size, left; bool write; };
typedef Uio *uio_t;
enum { UIO_SYSSPACE, UIO_READ, UIO_WRITE, IO_SYNC = 4, FREAD = 1, FWRITE = 2, F_FULLFSYNC = 51 };
#define CAST_USER_ADDR_T(p) (p)
static inline vfs_context_t vfs_context_create(void *) { static vfs_context c; return &c; }
static inline int vnode_open(const char *, int, int, int, vnode_t *v, vfs_context_t) { if (drive->fails) return drive->fails; if (!drive->there) drive->there = true, drive->size = 0; *v = drive; return 0; }
static inline int vnode_close(vnode_t, int, vfs_context_t) { return 0; }
static inline bool vnode_isreg(vnode_t) { return true; }
static inline uio_t uio_create(int, int, int, int w) { return new Uio{nullptr, 0, 0, w == UIO_WRITE}; }
static inline void uio_addiov(uio_t u, char *p, size_t n) { u->at = p, u->size = u->left = n; }
static inline size_t uio_resid(uio_t u) { return u->left; }
static inline void uio_free(uio_t u) { delete u; }
static inline int VNOP_READ(vnode_t v, uio_t u, int, vfs_context_t) { const size_t n = v->size < u->size ? v->size : u->size; memcpy(u->at, v->file, n); u->left -= n; return 0; }
static inline int VNOP_WRITE(vnode_t v, uio_t u, int, vfs_context_t)
{
	if (v->cut) _exit(99);
	memcpy(v->file, u->at, u->size); if (v->size < u->size) v->size = u->size;
	u->left = 0; v->writes++; return 0;
}
static inline int VNOP_IOCTL(vnode_t, int, void *, int, vfs_context_t) { return 0; }
struct IOLock { pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER; pthread_cond_t c = PTHREAD_COND_INITIALIZER; };
typedef uint64_t AbsoluteTime;
enum { THREAD_UNINT, THREAD_TIMED_OUT, THREAD_AWAKENED };
#define NSEC_PER_SEC 1000000000u
static inline IOLock *IOLockAlloc() { return new IOLock; }
static inline void IOLockLock(IOLock *l) { pthread_mutex_lock(&l->m); }
static inline void IOLockUnlock(IOLock *l) { pthread_mutex_unlock(&l->m); }
static inline void IOLockSleep(IOLock *l, void *, int) { pthread_cond_wait(&l->c, &l->m); }
static inline int IOLockSleepDeadline(IOLock *l, void *, AbsoluteTime, int) { pthread_cond_wait(&l->c, &l->m); return THREAD_AWAKENED; }
static inline void IOLockWakeup(IOLock *l, void *, bool) { pthread_cond_broadcast(&l->c); }
static inline void clock_interval_to_deadline(uint32_t, uint32_t, AbsoluteTime *t) { *t = 0; }
static inline void *IOMallocZero(size_t n) { return calloc(1, n); }
static inline void IOFree(void *p, size_t) { free(p); }
static inline int sysctlbyname(const char *, void *, size_t *, void *, size_t) { return ENOENT; }
