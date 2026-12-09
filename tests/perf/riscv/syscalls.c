/* Just enough of newlib's system layer for the frame bench on QEMU "virt": output to its UART, a heap after .bss,
 * and exit through the test device, which ends QEMU. */
#include <errno.h>
#include <stdint.h>
#include <sys/stat.h>
#include <reent.h>
#include <string.h>
#include <unistd.h>
#define UART ((volatile uint8_t *)0x10000000)
#define TEST_FINISHER ((volatile uint32_t *)0x100000)
extern char __heap_start[];
static char *heap_end = __heap_start;
void *_sbrk(int incr) { char *prev = heap_end; heap_end += incr; return prev; }
int _write(int fd, const char *buf, int len) { (void)fd; for (int i = 0; i < len; ++i) *UART = buf[i]; return len; }
int _read(int fd, char *buf, int len) { (void)fd; (void)buf; (void)len; return 0; }
int _close(int fd) { (void)fd; return -1; }
int _lseek(int fd, int off, int whence) { (void)fd; (void)off; (void)whence; return 0; }
int _fstat(int fd, struct stat *st) { (void)fd; st->st_mode = S_IFCHR; return 0; }
int _isatty(int fd) { (void)fd; return 1; }
int _getpid(void) { return 1; }
/* ESP's newlib asks the OS for the reentrancy state (ESP-IDF provides it); one is enough here. */
struct _reent *__getreent(void) {
    static struct _reent state;
    static int ready;
    if (!ready) { _REENT_INIT_PTR(&state); ready = 1; }
    return &state;
}
int _kill(int pid, int sig) { (void)pid; static const char m[] = "abort()\n"; _write(1, m, sizeof m - 1); _exit(sig ? sig : 1); }
int _open(const char *name, int flags, int mode) { (void)name; (void)flags; (void)mode; return -1; }
int _gettimeofday(void *tv, void *tz) { (void)tv; (void)tz; return 0; }
int _unlink(const char *name) { (void)name; return -1; }
int _link(const char *a, const char *b) { (void)a; (void)b; return -1; }
void _exit(int code) { *TEST_FINISHER = code ? ((uint32_t)code << 16) | 0x3333 : 0x5555; for (;;) {} }
/* Instructions retired so far: with -icount QEMU counts one cycle per instruction. */
int64_t frame_bench_instructions(void) {
    uint32_t hi, lo, hi2;
    do { __asm__ volatile("csrr %0, mcycleh" : "=r"(hi)); __asm__ volatile("csrr %0, mcycle" : "=r"(lo));
         __asm__ volatile("csrr %0, mcycleh" : "=r"(hi2)); } while (hi != hi2);
    return ((int64_t)hi << 32) | lo;
}
/* One thread: locks always succeed (libstdc++'s std::mutex lands here). */
int pthread_mutex_lock(void *m) { (void)m; return 0; }
int pthread_mutex_unlock(void *m) { (void)m; return 0; }
int pthread_mutex_trylock(void *m) { (void)m; return 0; }
int pthread_mutex_init(void *m, const void *a) { (void)m; (void)a; return 0; }
int pthread_mutex_destroy(void *m) { (void)m; return 0; }
int pthread_once(int *once, void (*fn)(void)) { if (!*once) { *once = 1; fn(); } return 0; }
