////////////// macros

#define _sa0(n)             register long eax asm("eax") = (long)(n);
#define _sa1(n,a)           \
        _sa0(n)             register long ebx asm("ebx") = (long)(a);
#define _sa2(n,a,b)         \
        _sa1(n,a)           register long ecx asm("ecx") = (long)(b);
#define _sa3(n,a,b,c)       \
        _sa2(n,a,b)         register long edx asm("edx") = (long)(c);
#define _sa4(n,a,b,c,d)     \
        _sa3(n,a,b,c)       register long esi asm("esi") = (long)(d);
#define _sa5(n,a,b,c,d,e)   \
        _sa4(n,a,b,c,d)     register long edi asm("edi") = (long)(e);
#define _sa6(n,a,b,c,d,e,f) \
        _sa5(n,a,b,c,d,e)   register long ebp asm("ebp") = (long)(f);

#define _syscall0(n) _sa0(n)                             \
    asm volatile( "int $0x80" : "+r"(eax) :: "memory" ); \
    return eax;

#define _syscall1(n,a) _sa1(n,a)            \
    asm volatile( "int $0x80" : "+r"(eax)   \
        : "r"(ebx)                          \
        : "memory" );                       \
    return eax;

#define _syscall2(n,a,b) _sa2(n,a,b)        \
    asm volatile( "int $0x80" : "+r"(eax)   \
        : "r"(ebx), "r"(ecx)                \
        : "memory" );                       \
    return eax;

#define _syscall3(n,a,b,c) _sa3(n,a,b,c)      \
    asm volatile( "int $0x80" : "+r"(eax)     \
        : "r"(ebx), "r"(ecx), "r"(edx)        \
        : "memory" );                         \
    return eax;

#define _syscall4(n,a,b,c,d) _sa4(n,a,b,c,d)       \
    asm volatile( "int $0x80" : "+r"(eax)          \
        : "r"(ebx), "r"(ecx), "r"(edx), "r"(esi)   \
        : "memory" );                              \
    return eax;

#define _syscall5(n,a,b,c,d,e) _sa5(n,a,b,c,d,e)            \
    asm volatile( "int $0x80" : "+r"(eax)                   \
        : "r"(ebx), "r"(ecx), "r"(edx), "r"(esi), "r"(edi)  \
        : "memory" );                                       \
    return eax;

#define _syscall6(n,a,b,c,d,e,f) _sa6(n,a,b,c,d,e,f)                 \
    asm volatile( "int $0x80" : "+r"(eax)                            \
        : "r"(ebx), "r"(ecx), "r"(edx), "r"(esi), "r"(edi), "r"(ebp) \
        : "memory" );                                                \
    return eax;

////////////// syscalls

static inline __attribute__((noreturn)) void exit(int code) {
    _sa1(1, code);
    asm volatile( "int $0x80" :: "r"(eax), "r"(ebx) : "memory" );
    __builtin_unreachable();
}

static inline long read(int fd, void *buf, size_t count)
    { _syscall3(3, fd, buf, count); }

static inline long write(int fd, const void *buf, size_t count)
    { _syscall3(4, fd, buf, count); }

static inline long open(const char *pathname, int flags, int mode)
    { _syscall3(5, pathname, flags, mode); }

static inline long close(int fd)
    { _syscall1(6, fd); }

static inline int execve(const char *pathname, char *const argv[], char *const envp[])
    { _syscall3(11, pathname, argv, envp); }

static inline long chdir(const char *path)
    { _syscall1(12, path); }

static inline long lseek(int fd, long offset, int whence)
    { _syscall3(19, fd, offset, whence); }

static inline long getpid(void)
    { _syscall0(20); }

static inline long kill(int pid, int sig)
    { _syscall2(37, pid, sig); }

static inline int ioctl(int fd, unsigned long request, void *arg)
    { _syscall3(54, fd, request, arg); }

static inline long fcntl(int fd, int cmd, long arg)
    { _syscall3(55, fd, cmd, arg); }

static inline int dup2(int oldfd, int newfd)
    { _syscall2(63, oldfd, newfd); }

static inline pid_t setsid(void)
    { _syscall0(66); }

static inline long readlink(const char *pathname, char *buf, size_t bufsize)
    { _syscall3(85, pathname, buf, bufsize); }

static inline long munmap(void *addr, size_t length)
    { _syscall2(91, addr, length); }

static inline long fchmod(int fd, mode_t mode)
    { _syscall2(94, fd, mode); }

static inline long statfs(const char *path, struct statfs *buf)
    { _syscall2(99, path, buf); }

static inline long wait4(int pid, int *status, int options, void *rusage)
    { _syscall4(114, pid, status, options, rusage); }

static inline long sysinfo(struct sysinfo *buf)
    { _syscall1(116, buf); }

static inline long clone(unsigned long flags, void *stack, int *ptid,
                       unsigned long tls, int *ctid)
    { _syscall5(120, flags, stack, ptid, tls, ctid); }

static inline long nanosleep(const struct timespec *request,
                                       struct timespec *remain)
    { _syscall2(162, request, remain); }

static inline long mremap_raw(void *old_address, size_t old_size,
                              size_t new_size, int flags)
    { _syscall4(163, old_address, old_size, new_size, flags); }

static inline void *mremap(void *old_address, size_t old_size,
                           size_t new_size, int flags)
    { return (void *)mremap_raw(old_address, old_size, new_size, flags); }

static inline long poll(struct pollfd *fds, unsigned long nfds,
                                  int timeout)
    { _syscall3(168, fds, nfds, timeout); }

/* ppoll(2): like poll(), but the timeout is a timespec, and Linux writes the time
 * left back to it, as select() did: a loop that counts down needs no clock. */
static inline long ppoll(struct pollfd *fds, unsigned long nfds,
                         struct timespec *ts, const sigset_t *sigmask)
    { _syscall4(309, fds, nfds, ts, sigmask); }

static inline long prctl(int opt, unsigned long arg2, unsigned long arg3,
                         unsigned long arg4, unsigned long arg5)
    { _syscall5(172, opt, arg2, arg3, arg4, arg5); }

static inline long rt_sigaction(int sig, const struct sigaction *act,
                                          struct sigaction *oact, size_t sigsetsize)
    { _syscall4(174, sig, act, oact, sigsetsize); }

static inline long getcwd(char *buf, size_t size)
    { _syscall2(183, buf, size); }

static inline long mmap_raw(void *addr, size_t length, int prot, int flags,
                            int fd, long offset)
    { _syscall6(192, addr, length, prot, flags, fd, offset); }

static inline long getuid(void)
    { _syscall0(199); }

static inline long madvise(void *addr, size_t len, int advice)
    { _syscall3(219, addr, len, advice); }

static inline long getdents64(int fd, void *dirp, size_t count)
    { _syscall3(220, fd, dirp, count); }

static inline void *mmap(void *addr, size_t length, int prot, int flags,
                         int fd, long offset)
    { return (void *)mmap_raw(addr, length, prot, flags, fd, offset); }

static inline long clock_gettime(int clk_id, struct timespec *tp)
    { _syscall2(265, clk_id, tp); }

static inline long mkdirat(int dirfd, const char *pathname, mode_t mode)
    { _syscall3(296, dirfd, pathname, mode); }

static inline long unlinkat(int dirfd, const char *pathname, int flags)
    { _syscall3(301, dirfd, pathname, flags); }

static inline long symlinkat(const char *target, int newdirfd, const char *linkpath)
    { _syscall3(304, target, newdirfd, linkpath); }

static inline long readlinkat(int dirfd, const char *pathname, char *buf, size_t bufsize)
    { _syscall4(305, dirfd, pathname, buf, bufsize); }

static inline long pipe2(int pipefd[2], int flags)
    { _syscall2(331, pipefd, flags); }

static inline long renameat2(int olddirfd, const char *oldpath, int newdirfd, const char *newpath, unsigned int flags)
    { _syscall5(353, olddirfd, oldpath, newdirfd, newpath, flags); }

static inline long getrandom(void *buf, size_t buflen, unsigned int flags)
    { _syscall3(355, buf, buflen, flags); }

static inline long socket(int domain, int type, int protocol)
    { _syscall3(359, domain, type, protocol); }

static inline long socketpair(int domain, int type, int protocol, int sv[2])
    { _syscall4(360, domain, type, protocol, sv); }

static inline long bind(int sockfd, const struct sockaddr *addr, int addrlen)
    { _syscall3(361, sockfd, addr, addrlen); }

static inline long connect(int sockfd,
                           const struct sockaddr *addr, int addrlen)
    { _syscall3(362, sockfd, addr, addrlen); }

static inline long listen(int sockfd, int backlog)
    { _syscall2(363, sockfd, backlog); }

static inline long accept4(int sockfd, void *addr, void *addrlen, int flags)
    { _syscall4(364, sockfd, addr, addrlen, flags); }

static inline long setsockopt(int fd, int level, int name, const void *val, unsigned int len)
    { _syscall5(366, fd, level, name, val, len); }

static inline long sendto(int sockfd,
                          const void *buf, size_t len, int flags,
                          const struct sockaddr *dest_addr, int addrlen)
    { _syscall6(369, sockfd, buf, len, flags, dest_addr, addrlen); }

static inline long sendmsg(int sockfd, const struct msghdr *msg, int flags)
    { _syscall3(370, sockfd, msg, flags); }

static inline long recvfrom(int sockfd, void *buf, size_t len, int flags,
                            struct sockaddr *src_addr, int *addrlen)
    { _syscall6(371, sockfd, buf, len, flags, src_addr, addrlen); }

static inline long recvmsg(int sockfd, struct msghdr *msg, int flags)
    { _syscall3(372, sockfd, msg, flags); }

static inline long statx(int dirfd, const char *pathname, int flags,
                         unsigned int mask, struct statx *statxbuf)
    { _syscall5(383, dirfd, pathname, flags, mask, statxbuf); }

/* No dedicated recv syscall on x86-32; recvfrom with NULL addr/addrlen. */
#define recv(sockfd, buf, len, flags) recvfrom(sockfd, buf, len, flags, 0, 0)

////////////// main

__attribute__((naked, unused)) static void sig_restorer(void)
    { asm volatile("movl $173, %eax\n\tint $0x80"); }
#define SIG_RESTORER sig_restorer

/* _start is naked: a main() inlined into it has no stack frame, and its locals
 * may land on top of argc, argv and the environment.  Mark a main() that needs
 * the stack with MAIN_FRAME to keep it a function of its own. */
#define MAIN_FRAME __attribute__((noinline))

#ifdef EXPORT__START
// prototype for main
__attribute__((noreturn)) static void main(int argc, char **argv);

__attribute__((naked))
__attribute__((noreturn)) void _start(void) {
    long *esp;
    asm volatile(
        // gcc-emitted code assume ebp contains "original esp", so copy that
        "mov  %%esp,%%ebp\n"
        // argc/argv retrieval from stack
        "movl %%esp, %0" : "=r"(esp));
    long argc = esp[0];
    char **argv = (char **)(esp + 1);
    main(argc, argv);
}
#endif
