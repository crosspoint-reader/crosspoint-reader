// The few system hooks the static C library expects. A module has no files, clock or threads.
#ifdef CPM_DEVICE
#include <errno.h>
#include <reent.h>
#include <stdint.h>
#include <sys/lock.h>
#include <sys/time.h>

void* malloc(size_t bytes);
void free(void* pointer);
void* calloc(size_t count, size_t bytes);
void* realloc(void* pointer, size_t bytes);
void abort(void);

static struct _reent state = _REENT_INIT(state);
struct _reent* __getreent(void) { return &state; }

void* _malloc_r(struct _reent* r, size_t bytes) {
  (void)r;
  return malloc(bytes);
}
void _free_r(struct _reent* r, void* pointer) {
  (void)r;
  free(pointer);
}
void* _calloc_r(struct _reent* r, size_t count, size_t bytes) {
  (void)r;
  return calloc(count, bytes);
}
void* _realloc_r(struct _reent* r, void* pointer, size_t bytes) {
  (void)r;
  return realloc(pointer, bytes);
}

void __assert_func(const char* file, int line, const char* function, const char* expression) {
  (void)file, (void)line, (void)function, (void)expression;
  abort();
}
void __stack_chk_fail(void) { abort(); }
void __cxa_pure_virtual(void) { abort(); }
void _exit(int code) {
  (void)code;
  abort();
  while (1) {
  }
}

struct __lock {
  int unused;
};
struct __lock __lock___sinit_recursive_mutex, __lock___sfp_recursive_mutex, __lock___atexit_recursive_mutex,
    __lock___at_quick_exit_mutex, __lock___malloc_recursive_mutex, __lock___env_recursive_mutex, __lock___tz_mutex,
    __lock___dd_hash_mutex, __lock___arc4random_mutex;
void __retarget_lock_init(_LOCK_T* lock) { *lock = &__lock___tz_mutex; }
void __retarget_lock_init_recursive(_LOCK_T* lock) { *lock = &__lock___tz_mutex; }
void __retarget_lock_close(_LOCK_T lock) { (void)lock; }
void __retarget_lock_close_recursive(_LOCK_T lock) { (void)lock; }
void __retarget_lock_acquire(_LOCK_T lock) { (void)lock; }
void __retarget_lock_acquire_recursive(_LOCK_T lock) { (void)lock; }
void __retarget_lock_release(_LOCK_T lock) { (void)lock; }
void __retarget_lock_release_recursive(_LOCK_T lock) { (void)lock; }

int _gettimeofday_r(struct _reent* r, struct timeval* now, void* zone) {
  (void)r, (void)zone;
  now->tv_sec = 0;
  now->tv_usec = 0;
  return 0;
}
_ssize_t _write_r(struct _reent* r, int fd, const void* data, size_t bytes) {
  (void)r, (void)fd, (void)data;
  return bytes;  // stderr messages of the libraries
}
_ssize_t _read_r(struct _reent* r, int fd, void* data, size_t bytes) {
  (void)fd, (void)data, (void)bytes;
  r->_errno = EBADF;
  return -1;
}
_off_t _lseek_r(struct _reent* r, int fd, _off_t offset, int whence) {
  (void)fd, (void)offset, (void)whence;
  r->_errno = EBADF;
  return -1;
}
int _open_r(struct _reent* r, const char* path, int flags, int mode) {
  (void)path, (void)flags, (void)mode;
  r->_errno = ENOENT;
  return -1;
}
int _close_r(struct _reent* r, int fd) {
  (void)fd;
  r->_errno = EBADF;
  return -1;
}
int _fstat_r(struct _reent* r, int fd, struct stat* info) {
  (void)fd, (void)info;
  r->_errno = EBADF;
  return -1;
}
void* _sbrk_r(struct _reent* r, ptrdiff_t bytes) {
  (void)bytes;
  r->_errno = ENOMEM;
  return (void*)-1;
}
int _kill_r(struct _reent* r, int pid, int signal) {
  (void)r, (void)pid, (void)signal;
  abort();
  return -1;
}
int _getpid_r(struct _reent* r) {
  (void)r;
  return 1;
}
int _isatty_r(struct _reent* r, int fd) {
  (void)r, (void)fd;
  return 0;
}
int _unlink_r(struct _reent* r, const char* path) {
  (void)path;
  r->_errno = ENOENT;
  return -1;
}
int _getentropy_r(struct _reent* r, void* data, size_t bytes) {
  (void)data, (void)bytes;
  r->_errno = ENOSYS;
  return -1;
}
#endif
typedef int cpmLibcUnit;

#if defined(CPM_OWN_HEAP) && !defined(CPM_DEVICE)
// The host's own strdup() would return memory that free() here does not know.
#include <stdlib.h>
#include <string.h>

char* strdup(const char* text) {
  const size_t bytes = strlen(text) + 1;
  return memcpy(malloc(bytes), text, bytes);
}
#endif
