/* open(2) flags whose asm-generic values differ from the x86 ones in _sys/_.h */
#undef  O_DIRECTORY
#define O_DIRECTORY 040000
#undef  O_NOFOLLOW
#define O_NOFOLLOW  0100000
#undef  O_LARGEFILE
#define O_LARGEFILE 0400000

////////////// macros

#define _sa0(n)                 register long x8 asm("x8") = (long)(n);
#define _sa1(n,a)               \
        _sa0(n)                 register long x0 asm("x0") = (long)(a);
#define _sa2(n,a,b)             \
        _sa1(n,a)               register long x1 asm("x1") = (long)(b);
#define _sa3(n,a,b,c)           \
        _sa2(n,a,b)             register long x2 asm("x2") = (long)(c);
#define _sa4(n,a,b,c,d)         \
        _sa3(n,a,b,c)           register long x3 asm("x3") = (long)(d);
#define _sa5(n,a,b,c,d,e)       \
        _sa4(n,a,b,c,d)         register long x4 asm("x4") = (long)(e);
#define _sa6(n,a,b,c,d,e,f)     \
        _sa5(n,a,b,c,d,e)       register long x5 asm("x5") = (long)(f);

#define _syscall0(n)        _sa0(n)                                   \
    register long x0 asm("x0");                                       \
    asm volatile( "svc #0" : "=r"(x0) : "r"(x8) : "memory" );         \
    return x0;

#define _syscall1(n,a)      _sa1(n,a)                                 \
    asm volatile( "svc #0" : "+r"(x0) : "r"(x8) : "memory" );         \
    return x0;

#define _syscall2(n,a,b)    _sa2(n,a,b)                               \
    asm volatile( "svc #0" : "+r"(x0)                                 \
        : "r"(x8), "r"(x1)                                            \
        : "memory" );                                                 \
    return x0;

#define _syscall3(n,a,b,c)  _sa3(n,a,b,c)                             \
    asm volatile( "svc #0" : "+r"(x0)                                 \
        : "r"(x8), "r"(x1), "r"(x2)                                   \
        : "memory" );                                                 \
    return x0;

#define _syscall4(n,a,b,c,d) _sa4(n,a,b,c,d)                          \
    asm volatile( "svc #0" : "+r"(x0)                                 \
        : "r"(x8), "r"(x1), "r"(x2), "r"(x3)                          \
        : "memory" );                                                 \
    return x0;

#define _syscall5(n,a,b,c,d,e) _sa5(n,a,b,c,d,e)                      \
    asm volatile( "svc #0" : "+r"(x0)                                 \
        : "r"(x8), "r"(x1), "r"(x2), "r"(x3), "r"(x4)                 \
        : "memory" );                                                 \
    return x0;

#define _syscall6(n,a,b,c,d,e,f) _sa6(n,a,b,c,d,e,f)                  \
    asm volatile( "svc #0" : "+r"(x0)                                 \
        : "r"(x8), "r"(x1), "r"(x2), "r"(x3), "r"(x4), "r"(x5)        \
        : "memory" );                                                 \
    return x0;

////////////// syscalls

static inline long getcwd(char *buf, size_t size)
    { _syscall2(17, buf, size); }

/* dup2 does not exist on aarch64/riscv64; dup3 with no flags, which
 * differs from dup2 only when oldfd == newfd (not used here).  */
static inline long dup2(int oldfd, int newfd)
    { _syscall3(24, oldfd, newfd, 0); }

static inline long fcntl(int fd, int cmd, long arg)
    { _syscall3(25, fd, cmd, arg); }

static inline int ioctl(int fd, unsigned long request, void *arg)
    { _syscall3(29, fd, request, arg); }

static inline long mkdirat(int dirfd, const char *pathname, mode_t mode)
    { _syscall3(34, dirfd, pathname, mode); }

static inline long unlinkat(int dirfd, const char *pathname, int flags)
    { _syscall3(35, dirfd, pathname, flags); }

static inline long symlinkat(const char *target, int newdirfd, const char *linkpath)
    { _syscall3(36, target, newdirfd, linkpath); }

static inline long statfs(const char *path, struct statfs *buf)
    { _syscall2(43, path, buf); }

static inline long chdir(const char *path)
    { _syscall1(49, path); }

static inline long fchmod(int fd, mode_t mode)
    { _syscall2(52, fd, mode); }

static inline long openat(int dirfd, const char *pathname, int flags, int mode)
    { _syscall4(56, dirfd, pathname, flags, mode); }

/* open does not exist on aarch64; express via openat with AT_FDCWD    */
#define open(pathname, flags, mode) openat(-100, pathname, flags, mode)

static inline long close(int fd)
    { _syscall1(57, fd); }

static inline long pipe2(int pipefd[2], int flags)
    { _syscall2(59, pipefd, flags); }

static inline long getdents64(int fd, void *dirp, size_t count)
    { _syscall3(61, fd, dirp, count); }

static inline long lseek(int fd, long offset, int whence)
    { _syscall3(62, fd, offset, whence); }

static inline long read(int fd, void *buf, size_t count)
    { _syscall3(63, fd, buf, count); }

static inline long write(int fd, const void *buf, size_t count)
    { _syscall3(64, fd, buf, count); }

static inline long ppoll(struct pollfd *fds, unsigned long nfds,
                         struct timespec *ts, const sigset_t *sigmask)
    { _syscall4(73, fds, nfds, ts, sigmask); }

/*  poll(2) does not exist on aarch64; ppoll is the direct  */
/*              syscall. Negative timeout → NULL timespec (infinite).  */
static inline long
poll(struct pollfd *fds, unsigned long nfds, int timeout_ms)
{
    if (timeout_ms < 0)
        { _syscall4(73, fds, nfds, 0, 0); }
    struct timespec ts = { timeout_ms / 1000,
                           (long)(timeout_ms % 1000) * 1000000L };
    _syscall4(73, fds, nfds, &ts, 0);
}

static inline long readlink(const char *pathname, char *buf, size_t bufsize)
    { _syscall4(78, -100, pathname, buf, bufsize); }   /* readlinkat(AT_FDCWD): no readlink here */

static inline long readlinkat(int dirfd, const char *pathname, char *buf, size_t bufsize)
    { _syscall4(78, dirfd, pathname, buf, bufsize); }

static inline void exit(int code) {
    _sa1(93, code);
    asm volatile("svc #0" : : "r"(x8), "r"(x0) : "memory");
    __builtin_unreachable();
}

static inline long nanosleep(const struct timespec *request, struct timespec *remain)
    { _syscall2(101, request, remain); }

static inline long clock_gettime(int clk_id, struct timespec *tp)
    { _syscall2(113, clk_id, tp); }

static inline long kill(int pid, int sig)
    { _syscall2(129, pid, sig); }

static inline long rt_sigaction(int sig, const struct sigaction *act,
                                struct sigaction *oact, size_t sigsetsize)
    { _syscall4(134, sig, act, oact, sigsetsize); }

static inline pid_t setsid(void)
    { _syscall0(157); }

static inline long prctl(int opt, unsigned long arg2, unsigned long arg3,
                         unsigned long arg4, unsigned long arg5)
    { _syscall5(167, opt, arg2, arg3, arg4, arg5); }

static inline long getpid(void)
    { _syscall0(172); }

static inline long getuid(void)
    { _syscall0(174); }

static inline long sysinfo(struct sysinfo *buf)
    { _syscall1(179, buf); }

static inline long socket(int domain, int type, int protocol)
    { _syscall3(198, domain, type, protocol); }

static inline long socketpair(int domain, int type, int protocol, int sv[2])
    { _syscall4(199, domain, type, protocol, sv); }

static inline long bind(int sockfd, const struct sockaddr *addr, int addrlen)
    { _syscall3(200, sockfd, addr, addrlen); }

static inline long listen(int sockfd, int backlog)
    { _syscall2(201, sockfd, backlog); }

static inline long connect(int sockfd, const struct sockaddr *addr, int addrlen)
    { _syscall3(203, sockfd, addr, addrlen); }

static inline long sendto(int sockfd, const void *buf, size_t len, int flags,
                          const struct sockaddr *dest_addr, int addrlen)
    { _syscall6(206, sockfd, buf, len, flags, dest_addr, addrlen); }

static inline long recvfrom(int sockfd, void *buf, size_t len, int flags,
                            struct sockaddr *src_addr, int *addrlen)
    { _syscall6(207, sockfd, buf, len, flags, src_addr, addrlen); }

/* recv does not exist on aarch64; express via recvfrom with addr=NULL */
#define recv(sockfd, buf, len, flags) recvfrom(sockfd, buf, len, flags, 0, 0)

static inline long setsockopt(int fd, int level, int name, const void *val, unsigned int len)
    { _syscall5(208, fd, level, name, val, len); }

static inline long sendmsg(int sockfd, const struct msghdr *msg, int flags)
    { _syscall3(211, sockfd, msg, flags); }

static inline long recvmsg(int sockfd, struct msghdr *msg, int flags)
    { _syscall3(212, sockfd, msg, flags); }

static inline long munmap(void *addr, size_t length)
    { _syscall2(215, addr, length); }

static inline long mremap_raw(void *old_address, size_t old_size,
                              size_t new_size, int flags)
    { _syscall4(216, old_address, old_size, new_size, flags); }

static inline long clone(unsigned long flags, void *stack, int *ptid,
                       unsigned long tls, int *ctid)
    { _syscall5(220, flags, stack, ptid, tls, ctid); }

static inline void *mremap(void *old_address, size_t old_size,
                           size_t new_size, int flags)
    { return (void *)mremap_raw(old_address, old_size, new_size, flags); }

static inline int execve(const char *pathname,
                          char *const argv[], char *const envp[])
    { _syscall3(221, pathname, argv, envp); }

static inline long mmap_raw(void *addr, size_t length, int prot, int flags,
                            int fd, long offset)
    { _syscall6(222, addr, length, prot, flags, fd, offset); }

static inline long madvise(void *addr, size_t len, int advice)
    { _syscall3(233, addr, len, advice); }

static inline long accept4(int sockfd, void *addr, void *addrlen, int flags)
    { _syscall4(242, sockfd, addr, addrlen, flags); }

static inline long wait4(int pid, int *status, int options, void *rusage)
    { _syscall4(260, pid, status, options, rusage); }

static inline void *mmap(void *addr, size_t length, int prot, int flags,
                         int fd, long offset)
    { return (void *)mmap_raw(addr, length, prot, flags, fd, offset); }

static inline long renameat2(int olddirfd, const char *oldpath, int newdirfd, const char *newpath, unsigned int flags)
    { _syscall5(276, olddirfd, oldpath, newdirfd, newpath, flags); }

static inline long getrandom(void *buf, size_t buflen, unsigned int flags)
    { _syscall3(278, buf, buflen, flags); }

static inline long statx(int dirfd, const char *pathname, int flags,
                         unsigned int mask, struct statx *statxbuf)
    { _syscall5(291, dirfd, pathname, flags, mask, statxbuf); }

////////////// main

/* No SIG_RESTORER: the kernel supplies its own return path on this arch. */

#ifdef EXPORT__START
/*
 * At process entry on Linux/AArch64:
 *
 *   [sp + 0]  = argc
 *   [sp + 8]  = argv[0]
 *   [sp + 16] = argv[1]
 *
 * We place &argc into x0 (the standard argument register for AAPCS64).
 */
__asm__ (
    ".pushsection .text.startup\n"
    ".globl _start\n"
    ".type _start, %function\n"
    "_start:\n"
    "mov x0, sp\n"
    ".popsection\n"
);

// forward declaration of main prototype, suitable for inlining
__attribute__((noreturn)) static void main(int argc, char **argv);

/* Previous code falls through here.
 * - 'used' prevents the compiler from optimizing it out.
 * - 'section(".text.startup")' so this is placed next to our assembly block.
 * - 'aligned(4)' guarantees no NOP padding is inserted.
 */
__attribute__((used, section(".text.startup"), aligned(4)))
static void _start_c(int *argc_pointer) {
    int argc = *argc_pointer;
    char **argv = (char **)((char *)argc_pointer + 8);
    main(argc, argv);
    __builtin_unreachable();
}
#endif
