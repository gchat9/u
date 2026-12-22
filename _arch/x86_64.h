////////////// macros

#define _sa0(n)                 register long rax asm("rax") = (long)(n);
#define _sa1(n,a)               \
        _sa0(n)                 register long rdi asm("rdi") = (long)(a);
#define _sa2(n,a,b)             \
        _sa1(n,a)               register long rsi asm("rsi") = (long)(b);
#define _sa3(n,a,b,c)           \
        _sa2(n,a,b)             register long rdx asm("rdx") = (long)(c);
#define _sa4(n,a,b,c,d)         \
        _sa3(n,a,b,c)           register long r10 asm("r10") = (long)(d);
#define _sa5(n,a,b,c,d,e)       \
        _sa4(n,a,b,c,d)         register long r8  asm("r8")  = (long)(e);
#define _sa6(n,a,b,c,d,e,f)     \
        _sa5(n,a,b,c,d,e)       register long r9  asm("r9")  = (long)(f);

#define _syscall0(n) _sa0(n)                                           \
    asm volatile( "syscall" : "+r"(rax)                                \
        :: "rcx", "r11", "memory" );                                   \
    return rax;

#define _syscall1(n,a) _sa1(n,a)                                       \
    asm volatile( "syscall" : "+r"(rax)                                \
        : "r"(rdi)                                                     \
        : "rcx", "r11", "memory" );                                    \
    return rax;

#define _syscall2(n,a,b) _sa2(n,a,b)                                   \
    asm volatile( "syscall" : "+r"(rax)                                \
        : "r"(rdi), "r"(rsi)                                           \
        : "rcx", "r11", "memory" );                                    \
    return rax;

#define _syscall3(n,a,b,c) _sa3(n,a,b,c)                               \
    asm volatile( "syscall" : "+r"(rax)                                \
        : "r"(rdi), "r"(rsi), "r"(rdx)                                 \
        : "rcx", "r11", "memory" );                                    \
    return rax;

#define _syscall4(n,a,b,c,d) _sa4(n,a,b,c,d)                           \
    asm volatile( "syscall" : "+r"(rax)                                \
        : "r"(rdi), "r"(rsi), "r"(rdx), "r"(r10)                       \
        : "rcx", "r11", "memory" );                                    \
    return rax;

#define _syscall5(n,a,b,c,d,e) _sa5(n,a,b,c,d,e)                       \
    asm volatile( "syscall" : "+r"(rax)                                \
        : "r"(rdi), "r"(rsi), "r"(rdx), "r"(r10), "r"(r8)              \
        : "rcx", "r11", "memory" );                                    \
    return rax;

#define _syscall6(n,a,b,c,d,e,f) _sa6(n,a,b,c,d,e,f)                   \
    asm volatile( "syscall" : "+r"(rax)                                \
        : "r"(rdi), "r"(rsi), "r"(rdx), "r"(r10), "r"(r8), "r"(r9)     \
        : "rcx", "r11", "memory" );                                    \
    return rax;

////////////// syscalls

static inline long read(int fd, void *buf, size_t count)
    { _syscall3(0, fd, buf, count); }

static inline long write(int fd, const void *buf, size_t count)
    { _syscall3(1, fd, buf, count); }

static inline long open(const char *pathname, int flags, int mode)
    { _syscall3(2, pathname, flags, mode); }

static inline long close(int fd)
    { _syscall1(3, fd); }

static inline long poll(struct pollfd *fds, unsigned long nfds, int timeout)
    { _syscall3(7, fds, nfds, timeout); }

/* ppoll(2): like poll(), but the timeout is a timespec, and Linux writes the time
 * left back to it, as select() did: a loop that counts down needs no clock. */
static inline long ppoll(struct pollfd *fds, unsigned long nfds,
                         struct timespec *ts, const sigset_t *sigmask)
    { _syscall4(271, fds, nfds, ts, sigmask); }

static inline long lseek(int fd, long offset, int whence)
    { _syscall3(8, fd, offset, whence); }

static inline long mmap_raw(void *addr, size_t length, int prot, int flags,
                            int fd, long offset)
    { _syscall6(9, addr, length, prot, flags, fd, offset); }

static inline void *mmap(void *addr, size_t length, int prot, int flags,
                         int fd, long offset)
    { return (void *)mmap_raw(addr, length, prot, flags, fd, offset); }

static inline long munmap(void *addr, size_t length)
    { _syscall2(11, addr, length); }

static inline long rt_sigaction(int sig, const struct sigaction *act,
                                struct sigaction *oact, size_t sigsetsize)
    { _syscall4(13, sig, act, oact, sigsetsize); }

static inline int ioctl(int fd, unsigned long request, void *arg)
    { _syscall3(16, fd, request, arg); }

static inline long mremap_raw(void *old_address, size_t old_size,
                              size_t new_size, int flags)
    { _syscall4(25, old_address, old_size, new_size, flags); }

static inline void *mremap(void *old_address, size_t old_size,
                           size_t new_size, int flags)
    { return (void *)mremap_raw(old_address, old_size, new_size, flags); }

static inline long madvise(void *addr, size_t len, int advice)
    { _syscall3(28, addr, len, advice); }

static inline long dup2(int oldfd, int newfd)
    { _syscall2(33, oldfd, newfd); }

static inline long nanosleep(const struct timespec *request,
                             struct timespec *remain)
    { _syscall2(35, request, remain); }

static inline long getpid(void)
    { _syscall0(39); }

static inline long socket(int domain, int type, int protocol)
    { _syscall3(41, domain, type, protocol); }

static inline long connect(int sockfd,
                           const struct sockaddr *addr, int addrlen)
    { _syscall3(42, sockfd, addr, addrlen); }

static inline long sendto(int sockfd,
                          const void *buf, size_t len, int flags,
                          const struct sockaddr *dest_addr, int addrlen)
    { _syscall6(44, sockfd, buf, len, flags, dest_addr, addrlen); }

static inline long recvfrom(int sockfd, void *buf, size_t len, int flags,
                            struct sockaddr *src_addr, int *addrlen)
    { _syscall6(45, sockfd, buf, len, flags, src_addr, addrlen); }

static inline long sendmsg(int sockfd, const struct msghdr *msg, int flags)
    { _syscall3(46, sockfd, msg, flags); }

static inline long recvmsg(int sockfd, struct msghdr *msg, int flags)
    { _syscall3(47, sockfd, msg, flags); }

static inline long bind(int sockfd, const struct sockaddr *addr, int addrlen)
    { _syscall3(49, sockfd, addr, addrlen); }

static inline long listen(int sockfd, int backlog)
    { _syscall2(50, sockfd, backlog); }

static inline long socketpair(int domain, int type, int protocol, int sv[2])
    { _syscall4(53, domain, type, protocol, sv); }

static inline long setsockopt(int fd, int level, int name, const void *val, unsigned int len)
    { _syscall5(54, fd, level, name, val, len); }

static inline long clone(unsigned long flags, void *stack, int *ptid,
                       int *ctid, unsigned long tls)
    { _syscall5(56, flags, stack, ptid, ctid, tls); }

static inline int execve(const char *pathname,
                          char *const argv[], char *const envp[])
    { _syscall3(59, pathname, argv, envp); }

static inline void exit(int code) {
    _sa1(60, code);
    asm volatile( "syscall" :: "r"(rax), "r"(rdi) : "memory" );
    __builtin_unreachable();
}

static inline long wait4(int pid, int *status, int options, void *rusage)
    { _syscall4(61, pid, status, options, rusage); }

static inline long kill(int pid, int sig)
    { _syscall2(62, pid, sig); }

/* recv does not exist as separate syscall here; express via recvfrom */
#define recv(sockfd, buf, len, flags) recvfrom(sockfd, buf, len, flags, 0, 0)

static inline long fcntl(int fd, int cmd, long arg)
    { _syscall3(72, fd, cmd, arg); }

static inline long getcwd(char *buf, size_t size)
    { _syscall2(79, buf, size); }

static inline long chdir(const char *path)
    { _syscall1(80, path); }

static inline long readlink(const char *pathname, char *buf, size_t bufsize)
    { _syscall3(89, pathname, buf, bufsize); }

static inline long fchmod(int fd, mode_t mode)
    { _syscall2(91, fd, mode); }

static inline long sysinfo(struct sysinfo *buf)
    { _syscall1(99, buf); }

static inline long getuid(void)
    { _syscall0(102); }

static inline pid_t setsid(void)
    { _syscall0(112); }

static inline long statfs(const char *path, struct statfs *buf)
    { _syscall2(137, path, buf); }

static inline long prctl(int opt, unsigned long arg2, unsigned long arg3,
                         unsigned long arg4, unsigned long arg5)
    { _syscall5(157, opt, arg2, arg3, arg4, arg5); }

static inline long getdents64(int fd, void *dirp, size_t count)
    { _syscall3(217, fd, dirp, count); }

static inline long clock_gettime(clockid_t clk_id, struct timespec *ts)
    { _syscall2(228, clk_id, ts); }

static inline long mkdirat(int dirfd, const char *pathname, mode_t mode)
    { _syscall3(258, dirfd, pathname, mode); }

static inline long unlinkat(int dirfd, const char *pathname, int flags)
    { _syscall3(263, dirfd, pathname, flags); }

static inline long symlinkat(const char *target, int newdirfd, const char *linkpath)
    { _syscall3(266, target, newdirfd, linkpath); }

static inline long readlinkat(int dirfd, const char *pathname, char *buf, size_t bufsize)
    { _syscall4(267, dirfd, pathname, buf, bufsize); }

static inline long accept4(int sockfd, void *addr, void *addrlen, int flags)
    { _syscall4(288, sockfd, addr, addrlen, flags); }

static inline long pipe2(int pipefd[2], int flags)
    { _syscall2(293, pipefd, flags); }

static inline long renameat2(int olddirfd, const char *oldpath, int newdirfd, const char *newpath, unsigned int flags)
    { _syscall5(316, olddirfd, oldpath, newdirfd, newpath, flags); }

static inline long getrandom(void *buf, size_t buflen, unsigned int flags)
    { _syscall3(318, buf, buflen, flags); }

static inline long statx(int dirfd, const char *pathname, int flags,
                         unsigned int mask, struct statx *statxbuf)
    { _syscall5(332, dirfd, pathname, flags, mask, statxbuf); }

/* The signal return trampoline: the kernel wants SA_RESTORER and this. */
__attribute__((naked, unused)) static void sig_restorer(void)
    { asm volatile("mov $15, %rax\n\tsyscall"); }
#define SIG_RESTORER sig_restorer

/* _start is naked: a main() inlined into it has no stack frame, and its locals
 * may land on top of argc, argv and the environment.  Mark a main() that needs
 * the stack with MAIN_FRAME to keep it a function of its own. */
#define MAIN_FRAME __attribute__((noinline))

#ifdef EXPORT__START
// prototype for main
__attribute__((noreturn)) static void main(int argc, char **argv);

__attribute__((naked)) __attribute__((noreturn)) void _start(void) {
    // argc/argv retrieval from stack
    long *rsp;
    asm volatile("movq %%rsp, %0" : "=r"(rsp));
    long argc = rsp[0];
    char ** argv = (char **)(rsp + 1);
    main(argc, argv);
}
#endif
