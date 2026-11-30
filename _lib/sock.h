#ifndef _LIB_SOCK_H
#define _LIB_SOCK_H

/*
 * The socket ABI of Linux, for the freestanding layer: the constants and the
 * structures of <sys/socket.h> and <sys/un.h> that the programs use, and the
 * CMSG_ macros of <sys/socket.h>.  The calls are in _arch/ (bind(), listen(),
 * accept4(), sendmsg(), recvmsg()); connect(), socket(), setsockopt() and
 * sendto() were there already.  struct sockaddr is the forward declaration of
 * _sys/_.h: a program that connects over AF_UNIX declares its own, or uses
 * struct sockaddr_un with a cast, as the calls take.
 */

#include <stddef.h>

#define AF_UNIX         1
#define SOCK_STREAM     1
#define SOCK_CLOEXEC    02000000      /* as O_CLOEXEC: for socket() and accept4() */
#define SOL_SOCKET      1
#define SO_RCVTIMEO    20
#define SO_SNDTIMEO    21
#define SCM_RIGHTS      1
#define MSG_DONTWAIT   0x40
#define MSG_CMSG_CLOEXEC 0x40000000   /* recvmsg(): the received fds are close-on-exec */

struct sockaddr_un {
    unsigned short sun_family;
    char           sun_path[108];
};

struct iovec {
    void  *iov_base;
    size_t iov_len;
};

struct msghdr {
    void         *msg_name;
    unsigned int  msg_namelen;
    struct iovec *msg_iov;
    size_t        msg_iovlen;
    void         *msg_control;
    size_t        msg_controllen;
    int           msg_flags;
};

struct cmsghdr {
    size_t cmsg_len;
    int    cmsg_level;
    int    cmsg_type;
};

#define CMSG_ALIGN(n)    (((n) + sizeof(size_t) - 1) & ~(sizeof(size_t) - 1))
#define CMSG_LEN(n)      (CMSG_ALIGN(sizeof(struct cmsghdr)) + (n))
#define CMSG_SPACE(n)    (CMSG_ALIGN(n) + CMSG_ALIGN(sizeof(struct cmsghdr)))
#define CMSG_DATA(c)     ((unsigned char *)(c) + CMSG_ALIGN(sizeof(struct cmsghdr)))
#define CMSG_FIRSTHDR(m) ((m)->msg_controllen >= sizeof(struct cmsghdr) \
                              ? (struct cmsghdr *)(m)->msg_control : (struct cmsghdr *)0)

#endif
