/* ============================================================
 *  syscalls.c — what newlib-nano needs from the system: stdout and
 *  stderr go to the console, malloc's heap is the AXI SRAM, and the
 *  rest say there's nothing there.
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#include "board.h"

#include <errno.h>
#include <stdint.h>
#include <sys/stat.h>

extern char _heap_start, _heap_end;

int   _write(int fd, const char *buf, int len);
int   _read(int fd, char *buf, int len);
int   _close(int fd);
int   _fstat(int fd, struct stat *st);
int   _isatty(int fd);
int   _lseek(int fd, int off, int whence);
void *_sbrk(intptr_t incr);
void  _exit(int code);
int   _kill(int pid, int sig);
int   _getpid(void);
int   _open(const char *path, int flags, ...);
int   _link(const char *old, const char *new_);
int   _unlink(const char *path);

int _write(int fd, const char *buf, int len) {
    if (fd != 1 && fd != 2) { errno = EBADF; return -1; }
    board_console_write(buf, (size_t)len);
    return len;
}

int _read(int fd, char *buf, int len) { (void)fd; (void)buf; (void)len; return 0; }
int _close(int fd) { (void)fd; errno = EBADF; return -1; }
int _isatty(int fd) { return fd <= 2; }
int _lseek(int fd, int off, int whence) { (void)fd; (void)off; (void)whence; errno = ESPIPE; return -1; }

int _fstat(int fd, struct stat *st) {
    (void)fd;
    st->st_mode = S_IFCHR;
    return 0;
}

void *_sbrk(intptr_t incr) {
    static char *brk = &_heap_start;
    if (incr > &_heap_end - brk || incr < &_heap_start - brk) { errno = ENOMEM; return (void *)-1; }
    char *old = brk;
    brk += incr;
    return old;
}

void _exit(int code) { (void)code; for (;;) __asm__ volatile("wfi"); }
int _kill(int pid, int sig) { (void)pid; (void)sig; errno = EINVAL; return -1; }
int _getpid(void) { return 1; }

/* No files of newlib's own: the guests' files are the library's volumes
 * (trashfs, hxFAT), which don't go through newlib. These are only here
 * because the library's code for a host's directories (off on bare metal)
 * links fopen, rename and remove. */
int _open(const char *path, int flags, ...) { (void)path; (void)flags; errno = ENOENT; return -1; }
int _link(const char *old, const char *new_) { (void)old; (void)new_; errno = ENOSYS; return -1; }
int _unlink(const char *path) { (void)path; errno = ENOENT; return -1; }
