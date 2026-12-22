/* session.c — detach/attach over a Unix domain socket
 *
 * Protocol (all multi-byte integers are native-endian; attach and detach
 * always use the same binary on the same machine):
 *
 *   Header (7 bytes):
 *     uint32_t  magic    0x55544D58  ('U','T','M','X')
 *     uint8_t   version  PROTO_VERSION
 *     uint8_t   cur_win  active window index
 *     uint8_t   nfds     number of PTY master fds (for SCM_RIGHTS)
 *
 *   Per slot (MAX_WINDOWS iterations, one byte even for empty slots):
 *     uint8_t   exists   0 = empty, skip; 1 = window present
 *     --- if exists:
 *     uint8_t   alive
 *     uint8_t   bell     1 = rang the bell while not current (Window.bell)
 *     uint16_t  argc     number of argv strings (0 = default shell)
 *       for each arg:
 *         uint16_t  len
 *         char      str[len]   (not NUL-terminated on wire)
 *     vt_serialize() output   (see vt.c for format)
 *
 *   One SCM_RIGHTS message carrying nfds PTY master fds (in slot order,
 *   alive windows only).
 *
 *   Client sends 1-byte ACK (0x06) to signal successful receipt.
 *   Daemon exits; the attaching client rebinds the socket.
 */

#define EXPORT_IMPLEMENTATIONS 1     /* the helpers of _lib/, see _sys/_.h */
#include "session.h"
#include "../_lib/vt.h"
#include "pty.h"
#include "render.h"
#include "status.h"
#include "window.h"
#include "input.h"
#include "fmt.h"

#ifdef X11_BACKEND
#include "x11_backend.h"
#endif

#include "../_sys/_.h"
#include "../_lib/heap.h"
#include "../_lib/sock.h"

#define PROTO_MAGIC   0x55544D58u
#define PROTO_VERSION 2u

/* ------------------------------------------------------------------ */
/* I/O helpers                                                          */
/* ------------------------------------------------------------------ */

/* The helpers of the protocol return 0, or -errno: the caller reports the error,
 * or passes it on.  An interrupted read or write is done again. */
static int write_all(int fd, const void *buf, size_t n)
{
    const char *p = buf;
    while (n) {
        long r = write(fd, p, n);
        if (r < 0) { if (r == -EINTR) continue; return (int)r; }
        p += r; n -= (size_t)r;
    }
    return 0;
}

static int read_all(int fd, void *buf, size_t n)
{
    char *p = buf;
    while (n) {
        long r = read(fd, p, n);
        if (r < 0) { if (r == -EINTR) continue; return (int)r; }
        if (r == 0) return -ECONNRESET;
        p += r; n -= (size_t)r;
    }
    return 0;
}

/* Returns the error of a helper, if it failed (-errno), from the function. */
#define TRY(e) do { int t_ = (e); if (t_ < 0) return t_; } while (0)

/* Size of whatever we display on: the terminal, or under X11_BACKEND our
 * window's grid (a terminal that happened to launch us is irrelevant, and
 * may be a different size or absent).  Rows include the status row. */
static void obs_screen_size(int *rows, int *cols)
{
#ifdef X11_BACKEND
    *rows = x11_backend_rows();
    *cols = x11_backend_columns();
#else
    struct winsz ws = {0};
    ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws);
    *rows = ws.row > 0 ? ws.row : 24;
    *cols = ws.col > 0 ? ws.col : 80;
#endif
}

/* ------------------------------------------------------------------ */
/* SCM_RIGHTS helpers                                                   */
/* ------------------------------------------------------------------ */

static int send_fds(int sock, int *fds, int n)
{
    char dummy = 0;
    struct iovec iov = { .iov_base = &dummy, .iov_len = 1 };

    char cmsgbuf[CMSG_SPACE(MAX_WINDOWS * sizeof(int))];
    size_t clen = CMSG_SPACE((size_t)n * sizeof(int));
    memset(cmsgbuf, 0, sizeof(cmsgbuf));

    struct msghdr msg = {
        .msg_iov        = &iov,
        .msg_iovlen     = 1,
        .msg_control    = cmsgbuf,
        .msg_controllen = clen,
    };
    struct cmsghdr *cmsg = CMSG_FIRSTHDR(&msg);
    cmsg->cmsg_level = SOL_SOCKET;
    cmsg->cmsg_type  = SCM_RIGHTS;
    cmsg->cmsg_len   = CMSG_LEN((size_t)n * sizeof(int));
    memcpy(CMSG_DATA(cmsg), fds, (size_t)n * sizeof(int));

    long r = sendmsg(sock, &msg, 0);
    return r < 0 ? (int)r : 0;
}

static int recv_fds(int sock, int *fds, int n)
{
    char dummy;
    struct iovec iov = { .iov_base = &dummy, .iov_len = 1 };

    char cmsgbuf[CMSG_SPACE(MAX_WINDOWS * sizeof(int))];
    memset(cmsgbuf, 0, sizeof(cmsgbuf));

    struct msghdr msg = {
        .msg_iov        = &iov,
        .msg_iovlen     = 1,
        .msg_control    = cmsgbuf,
        .msg_controllen = sizeof(cmsgbuf),
    };
    long r = recvmsg(sock, &msg, MSG_CMSG_CLOEXEC);   /* a pty master must not reach the programs */
    if (r < 0) return (int)r;

    struct cmsghdr *cmsg = CMSG_FIRSTHDR(&msg);
    if (!cmsg || cmsg->cmsg_type != SCM_RIGHTS) return -EPROTO;
    int got = (int)((cmsg->cmsg_len - CMSG_LEN(0)) / sizeof(int));
    if (got != n) return -EPROTO;

    memcpy(fds, CMSG_DATA(cmsg), (size_t)n * sizeof(int));
    return 0;
}

/* ------------------------------------------------------------------ */
/* Protocol: send                                                       */
/* ------------------------------------------------------------------ */

static int send_session(int fd, Window *wins[], int cur)
{
    /* Build PTY fd list (alive windows, in slot order) */
    int pty_fds[MAX_WINDOWS];
    int nfds = 0;
    for (int i = 0; i < MAX_WINDOWS; i++)
        if (wins[i] && wins[i]->alive && wins[i]->pty.master >= 0)
            pty_fds[nfds++] = wins[i]->pty.master;

    uint32_t magic = PROTO_MAGIC;
    uint8_t  ver   = PROTO_VERSION;
    uint8_t  ucur  = (uint8_t)cur;
    uint8_t  unfds = (uint8_t)nfds;

    TRY(write_all(fd, &magic, 4));
    TRY(write_all(fd, &ver,   1));
    TRY(write_all(fd, &ucur,  1));
    TRY(write_all(fd, &unfds, 1));

    for (int i = 0; i < MAX_WINDOWS; i++) {
        uint8_t exists = wins[i] ? 1 : 0;
        TRY(write_all(fd, &exists, 1));
        if (!exists) continue;

        Window *w = wins[i];

        uint8_t alive = w->alive ? 1 : 0;
        TRY(write_all(fd, &alive, 1));
        uint8_t bell = w->bell ? 1 : 0;
        TRY(write_all(fd, &bell, 1));

        /* Child PID — needed by the new process for /proc/<pid>/comm */
        int32_t cpid = (int32_t)w->pty.child;
        TRY(write_all(fd, &cpid, 4));

        /* argv */
        uint16_t argc = 0;
        if (w->argv) while (w->argv[argc]) argc++;
        TRY(write_all(fd, &argc, 2));
        for (uint16_t j = 0; j < argc; j++) {
            uint16_t slen = (uint16_t)strlen(w->argv[j]);
            TRY(write_all(fd, &slen,       2));
            TRY(write_all(fd, w->argv[j], slen));
        }

        /* VT state (includes cell grids); its own errors have no -errno */
        if (vt_serialize(&w->vt, fd) < 0) return -EIO;
    }

    /* All PTY master fds in one SCM_RIGHTS message */
    if (nfds > 0) TRY(send_fds(fd, pty_fds, nfds));

    return 0;
}

/* ------------------------------------------------------------------ */
/* Protocol: receive                                                    */
/* ------------------------------------------------------------------ */

static int recv_session(int fd, Window *wins[], int *cur_out)
{
    uint32_t magic;
    uint8_t  ver, ucur, unfds;

    TRY(read_all(fd, &magic, 4));
    if (magic != PROTO_MAGIC) return -EPROTO;
    TRY(read_all(fd, &ver,   1));
    if (ver != PROTO_VERSION) return -EPROTO;
    TRY(read_all(fd, &ucur,  1));
    TRY(read_all(fd, &unfds, 1));

    *cur_out = ucur;

    /* Track which slot each fd belongs to (alive windows, slot order) */
    int pty_slot[MAX_WINDOWS];
    int nfds_seen = 0;

    for (int i = 0; i < MAX_WINDOWS; i++) {
        uint8_t exists;
        TRY(read_all(fd, &exists, 1));
        if (!exists) { wins[i] = NULL; continue; }

        Window *w = window_new();
        if (!w) return -ENOMEM;
        wins[i]          = w;
        w->pty.master    = -1;  /* filled from SCM_RIGHTS below */
        w->pty.child     = 0;   /* unknown after re-attach; EIO detects death */

        uint8_t alive;
        TRY(read_all(fd, &alive, 1));
        w->alive = alive;

        uint8_t bell;
        TRY(read_all(fd, &bell, 1));
        w->bell = bell != 0;

        int32_t cpid;
        TRY(read_all(fd, &cpid, 4));
        w->pty.child = (int)cpid;

        /* argv */
        uint16_t argc;
        TRY(read_all(fd, &argc, 2));
        if (argc > 0) {
            w->argv = window_argv_alloc((size_t)argc + 1);
            if (!w->argv) return -ENOMEM;
            for (uint16_t j = 0; j < argc; j++) {
                uint16_t slen;
                TRY(read_all(fd, &slen, 2));
                w->argv[j] = window_str_alloc((size_t)slen + 1);
                if (!w->argv[j]) return -ENOMEM;
                TRY(read_all(fd, w->argv[j], slen));
                /* NUL is already there: the memory is zeroed */
            }
        }

        /* VT state */
        if (vt_deserialize(&w->vt, fd) < 0) return -EIO;

        if (w->alive) pty_slot[nfds_seen++] = i;
    }

    if (nfds_seen != (int)unfds) return -EPROTO;

    /* Receive PTY master fds and assign them in slot order */
    if (unfds > 0) {
        int ptyfds[MAX_WINDOWS];
        TRY(recv_fds(fd, ptyfds, (int)unfds));
        for (int k = 0; k < (int)unfds; k++) {
            int slot = pty_slot[k];
            wins[slot]->pty.master = ptyfds[k];
            /* pty_open sets O_NONBLOCK; replicate that here */
            long fl = fcntl(ptyfds[k], F_GETFL, 0);
            if (fl >= 0) fcntl(ptyfds[k], F_SETFL, fl | O_NONBLOCK);
        }
    }

    return 0;
}

/* ------------------------------------------------------------------ */
/* Cursor-position reports                                              */
/* ------------------------------------------------------------------ */

/* The program that asked for its cursor position is waiting for the answer,
 * and the answer is the window's own state, so it is given when the output
 * is read: not when the window happens to be on screen.  Written without
 * blocking: a program that is not reading its input drops the reply. */
void window_answer_cpr(Window *w)
{
    if (!w->vt.cpr_requested || w->pty.master < 0) return;
    w->vt.cpr_requested = false;

    char reply[32];
    size_t n = join(reply, sizeof reply, "\033[", DEC(w->vt.scr.cur_row + 1), ";",
                    DEC(w->vt.scr.cur_col + 1), "R");
    (void)write(w->pty.master, reply, n);
}

/* ------------------------------------------------------------------ */
/* Daemon loop                                                          */
/* ------------------------------------------------------------------ */

/* Read one chunk of a window's output while detached and feed it to the VT,
 * as the live loop does, so that the screen a later attach receives is
 * current and cursor-position requests get their answer.  One read, not a
 * drain: a program writing faster than it can be parsed must not keep us
 * from serving an attach.  Returns -1 once the program's side has closed. */
static int daemon_pump(Window *w)
{
    uint8_t buf[4096];
    long n = read(w->pty.master, buf, sizeof buf);
    if (n > 0) {
        vt_feed(&w->vt, buf, (size_t)n);
        window_answer_cpr(w);
    }
    return n > 0 || n == -EAGAIN ? 0 : -1;
}

/* Serve one connection.  Returns 1 if it was an attach that got the whole
 * session, after which this daemon is no longer needed; anything else (the
 * probe session_listen() makes, an observer, a client that went away) is
 * dropped and the daemon carries on. */
static int daemon_serve(int sock, Window *wins[], int cur)
{
    long c = accept4(sock, NULL, NULL, SOCK_CLOEXEC);
    if (c < 0) return 0;
    int conn = (int)c;

    /* The programs wait on us: a client that connects and then says nothing
     * (or stops reading) must not hold them up for long. */
    struct timeval tmo = { 0, 500000 };
    setsockopt(conn, SOL_SOCKET, SO_RCVTIMEO, &tmo, sizeof tmo);
    setsockopt(conn, SOL_SOCKET, SO_SNDTIMEO, &tmo, sizeof tmo);

    int ok = 0;
    uint8_t type = 0, cmd = 0;
    if (read_all(conn, &type, 1) == 0 && type == '?') {
        uint8_t resp = 'D';
        write_all(conn, &resp, 1);
        if (read_all(conn, &cmd, 1) == 0 && cmd == SESSION_TYPE_ATTACH)
            ok = send_session(conn, wins, cur) == 0;
    }
    if (ok) {
        uint8_t ack;
        read_all(conn, &ack, 1);
    }
    close(conn);
    return ok;
}

static void daemon_run(int sock, Window *wins[], int cur)
{
    /* One entry per window slot, then the listening socket.  poll() skips a
     * negative fd: that is a slot with no live program, or one whose child
     * has exited (its master stays open and is handed over by the next
     * attach, which notices the hangup as it always has; a hung-up master
     * would be readable for ever, so it is not watched). */
    struct pollfd p[MAX_WINDOWS + 1];
    for (int i = 0; i < MAX_WINDOWS; i++) {
        p[i].fd = wins[i] && wins[i]->alive ? wins[i]->pty.master : -1;
        p[i].events = POLLIN;
    }
    p[MAX_WINDOWS].fd = sock;
    p[MAX_WINDOWS].events = POLLIN;

    for (;;) {
        long pr = poll(p, MAX_WINDOWS + 1, -1);
        if (pr < 0) {
            if (pr == -EINTR) continue;
            exit(1);
        }

        /* Keep every program's output going: a program whose pty is not
         * read blocks in write() once the kernel's buffer is full. */
        for (int i = 0; i < MAX_WINDOWS; i++)
            if (p[i].revents && daemon_pump(wins[i]) < 0)
                p[i].fd = -1;

        if (p[MAX_WINDOWS].revents && daemon_serve(sock, wins, cur)) {
            close(sock);
            /* Do NOT unlink here: the new live instance that just received
             * the session will call session_rebind() to rebind the path.
             * Unlinking by path here would race against that and delete
             * their fresh socket. */
            exit(0);
        }
    }
}

/* ------------------------------------------------------------------ */
/* Public API                                                           */
/* ------------------------------------------------------------------ */

int session_listen(void)
{
    /* close-on-exec: the programs of the windows must not inherit it */
    long s = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (s < 0) { perr("mux: socket", (int)-s); return (int)s; }
    int sock = (int)s;

    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    strlcpy(addr.sun_path, MUX_SOCKET_PATH, sizeof(addr.sun_path));

    /* Check whether the socket is live before touching it.
     * Connect with a throw-away fd: success means a daemon is already
     * listening → refuse.  ECONNREFUSED / ENOENT means stale or absent
     * → safe to unlink and rebind. */
    {
        long probe = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        if (probe >= 0) {
            if (connect((int)probe, (struct sockaddr *)&addr, sizeof(addr)) == 0) {
                close((int)probe);
                close(sock);
                return -EADDRINUSE;
            }
            close((int)probe);
        }
        unlink(MUX_SOCKET_PATH);   /* stale or absent — remove if present */
    }
    long r = bind(sock, (struct sockaddr *)&addr, sizeof(addr));
    if (r < 0) {
        perr("mux: bind " MUX_SOCKET_PATH, (int)-r); close(sock); return (int)r;
    }
    r = listen(sock, 1);
    if (r < 0) {
        perr("mux: listen", (int)-r); close(sock); unlink(MUX_SOCKET_PATH); return (int)r;
    }
    return sock;
}

/*
 * Like session_listen but skips the liveness probe and unlinks
 * unconditionally.  Use when we know the previous owner (a daemon we
 * just detached from) is exiting and the socket file is stale-or-gone.
 */
int session_rebind(void)
{
    /* close-on-exec: the programs of the windows must not inherit it */
    long s = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (s < 0) { perr("mux: socket", (int)-s); return (int)s; }
    int sock = (int)s;

    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    strlcpy(addr.sun_path, MUX_SOCKET_PATH, sizeof(addr.sun_path));

    unlink(MUX_SOCKET_PATH);
    long r = bind(sock, (struct sockaddr *)&addr, sizeof(addr));
    if (r < 0) {
        perr("mux: bind " MUX_SOCKET_PATH, (int)-r); close(sock); return (int)r;
    }
    r = listen(sock, 1);
    if (r < 0) {
        perr("mux: listen", (int)-r); close(sock); unlink(MUX_SOCKET_PATH); return (int)r;
    }
    return sock;
}

void session_detach(int sock, Window *wins[], int cur)
{
    int pid = fork();
    if (pid < 0) {
        perr("mux: fork", -pid);
        exit(1);
    }

    if (pid > 0) {
        /* Parent: terminal already restored by caller.
         * Close our copy of the socket — the child (daemon) keeps it. */
        close(sock);
        exit(0);
    }

    /* Child: become a headless daemon */
    setsid();

    long devnull = open("/dev/null", O_RDWR, 0);
    if (devnull >= 0) {
        dup2((int)devnull, STDIN_FILENO);
        dup2((int)devnull, STDOUT_FILENO);
        dup2((int)devnull, STDERR_FILENO);
        if (devnull > STDERR_FILENO) close((int)devnull);
    }

    /* The socket was created without FD_CLOEXEC in the daemon — we need
     * it to survive.  Clear CLOEXEC now that we are the daemon process. */
    fcntl(sock, F_SETFD, 0);

    daemon_run(sock, wins, cur);
    /* never reached */
}

int session_attach(Window *wins[], int *cur_out,
                   int *new_session_sock_out, int *obs_fd_out)
{
    if (new_session_sock_out) *new_session_sock_out = -1;
    if (obs_fd_out)           *obs_fd_out           = -1;

    /* close-on-exec: the programs of the windows must not inherit it */
    long s = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (s < 0) { perr("mux: socket", (int)-s); return (int)s; }
    int sock = (int)s;

    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    strlcpy(addr.sun_path, MUX_SOCKET_PATH, sizeof(addr.sun_path));

    long r = connect(sock, (struct sockaddr *)&addr, sizeof(addr));
    if (r < 0) {
        perr("mux: connect", (int)-r); close(sock); return (int)r;
    }

    /* Query: find out if we're talking to a daemon or a live instance */
    uint8_t query = '?';
    int e = write_all(sock, &query, 1);
    if (e < 0) {
        perr("mux: write", -e); close(sock); return e;
    }
    uint8_t resp = 0;
    e = read_all(sock, &resp, 1);
    if (e < 0) {
        perr("mux: read", -e); close(sock); return e;
    }

    if (resp == 'L') {
        /*
         * Live instance: perform a role-reversal takeover.
         * Old-live sends us its session state + PTY fds + session socket.
         * We become the new live instance; old-live becomes observer.
         */
        uint8_t ttype = SESSION_TYPE_TAKEOVER;
        e = write_all(sock, &ttype, 1);
        if (e < 0) { close(sock); return e; }

        /* Receive window state and PTY master fds */
        e = recv_session(sock, wins, cur_out);
        if (e < 0) {
            perr("mux: recv_session", -e); close(sock); return e;
        }

        /* ACK */
        uint8_t ack = 0x06;
        write_all(sock, &ack, 1);

        /* Receive the session listening socket from old-live via SCM_RIGHTS */
        int new_session_sock = -1;
        e = recv_fds(sock, &new_session_sock, 1);
        if (e < 0) {
            perr("mux: recv session socket", -e); close(sock); return e;
        }
        fcntl(new_session_sock, F_SETFD, FD_CLOEXEC);

        /* Send our terminal size so old-live can enter observe at right dims */
        int r2, c2;
        obs_screen_size(&r2, &c2);
        int16_t my_rows = (int16_t)r2, my_cols = (int16_t)c2;
        write_all(sock, &my_rows, 2);
        write_all(sock, &my_cols, 2);

        /* Pass acquired fds back to caller via output params */
        *new_session_sock_out = new_session_sock;
        *obs_fd_out           = sock;

        return 0;
    }

    if (resp != 'D') { close(sock); return -EPROTO; }

    uint8_t atype = SESSION_TYPE_ATTACH;
    e = write_all(sock, &atype, 1);
    if (e < 0) {
        perr("mux: write", -e); close(sock); return e;
    }

    e = recv_session(sock, wins, cur_out);
    if (e < 0) {
        perr("mux: receive session", -e); close(sock); return e;
    }

    /* ACK tells the daemon it can exit */
    uint8_t ack = 0x06;
    write_all(sock, &ack, 1);
    close(sock);
    return 0;
}

/* ObsHeader is defined in session.h */

/* Send one complete screen frame including status bar.
 * wins[] and cur_win supply metadata for the status bar. */
int session_observer_push(int obs_fd, const Screen *s,
                          Window *wins[], int cur_win)
{
    /* Collect window metadata */
    int   pids[MAX_WINDOWS]   = {0};
    bool  exists[MAX_WINDOWS] = {false};
    bool  alive[MAX_WINDOWS]  = {false};
    ObsHeader h;
    memset(&h, 0, sizeof(h));
    h.rows        = (int16_t)s->rows;
    h.cols        = (int16_t)s->cols;
    h.cur_row     = (int16_t)s->cur_row;
    h.cur_col     = (int16_t)s->cur_col;
    h.cur_visible = s->cur_visible ? 1 : 0;
    h.cur_win     = (uint8_t)cur_win;
    h.mouse       = (uint8_t)(s->mouse_mode | s->mouse_enc << 2 | (s->bracketed_paste ? 16 : 0));
    for (int i = 0; i < MAX_WINDOWS; i++) {
        exists[i] = wins[i] != NULL;
        alive[i]  = wins[i] && wins[i]->alive;
        pids[i]   = (wins[i] && wins[i]->alive) ? wins[i]->pty.child : 0;
        if (exists[i]) h.win_exists_mask |= (uint16_t)(1u << i);
        if (alive[i])  h.win_alive_mask  |= (uint16_t)(1u << i);
        if (wins[i] && wins[i]->bell) h.win_bell_mask |= (uint16_t)(1u << i);
        if (i < 10)    h.win_pids[i]      = (int32_t)pids[i];
    }

    /* The status bar is not sent: the header carries the window table, and
     * an observer draws the bar from it itself (status_len stays 0; a
     * reader of this format skips that many bytes after the cells). */
    h.status_len = 0;

    TRY(write_all(obs_fd, &h, sizeof(h)));

    size_t row_bytes = (size_t)s->cols * sizeof(Cell);
    for (int r = 0; r < s->rows; r++)
        TRY(write_all(obs_fd, vt_row(s, r, 0), row_bytes));

    return 0;
}

int session_observer_init(int obs_fd, const Screen *s, int rows, int cols,
                          Window *wins[], int cur_win)
{
    /* Send the session's own terminal dimensions first */
    int16_t sr = (int16_t)rows, sc = (int16_t)cols;
    TRY(write_all(obs_fd, &sr, 2));
    TRY(write_all(obs_fd, &sc, 2));
    return session_observer_push(obs_fd, s, wins, cur_win);
}

/* ------------------------------------------------------------------ */
/* Observer client                                                      */
/* ------------------------------------------------------------------ */


/* Shared observe loop, entered after connection and size exchange.
 * sock must already have responded to '?' with 'L', sent 'O', and
 * received ses_rows/ses_cols. */


/* ------------------------------------------------------------------ */
/* Observe: screen frame wire format                                    */
/*                                                                      */
/* Server → client stream:                                              */
/*   [ObsHeader][Cell × rows × cols in logical row order] repeated     */
/*                                                                      */
/* ObsHeader.rows/cols are the SESSION dimensions; the observer clips   */
/* or pads its own terminal to fit.  A zero-rows header signals EOF.   */

/* The observer's front end.  The protocol loop below is the same for a
 * terminal and for an X11 window; what differs is gathered in these
 * helpers: setting up and leaving the display, where keys come from, and
 * how a frame's status bar is shown. */

#ifndef X11_BACKEND
static volatile int obs_winch_flag = 0;
static void obs_on_winch(int sig) { (void)sig; obs_winch_flag = 1; }
#endif

typedef struct {
#ifndef X11_BACKEND
    struct ktermios saved;
    struct sigaction old_winch;
#else
    char unused;
#endif
} ObsTerm;

static void obs_term_enter(ObsTerm *t)
{
#ifndef X11_BACKEND
    (void)write(STDOUT_FILENO, "\033[?1049h", 8);
    struct ktermios raw;
    ioctl(STDIN_FILENO, TCGETS, &t->saved);
    raw = t->saved;
    termios_raw(&raw);
    ioctl(STDIN_FILENO, TCSETSF, &raw);

    obs_winch_flag = 0;
    sigaction_save(SIGWINCH, obs_on_winch, 0, &t->old_winch);
#else
    (void)t;
#endif
}

static void obs_term_leave(ObsTerm *t)
{
#ifndef X11_BACKEND
    rt_sigaction(SIGWINCH, &t->old_winch, 0, 8);
    ioctl(STDIN_FILENO, TCSETSF, &t->saved);
    (void)write(STDOUT_FILENO, "\033[?25h\033[?1049l", 14);
#else
    (void)t;
#endif
}

/* fd to select() on for local input. */
static int obs_input_fd(void)
{
#ifdef X11_BACKEND
    return x11_backend_fd();
#else
    return STDIN_FILENO;
#endif
}

/* Read local key bytes (called when obs_input_fd() is readable).
 * Returns the count, or -1 if this client should disconnect: the
 * terminal hung up, or the X window was closed or its connection lost.
 * *relayout is set if the display itself changed (X11: exposed or
 * resized; a terminal reports that through SIGWINCH instead). */
static int obs_read_keys(uint8_t *buf, int cap, int *relayout)
{
#ifdef X11_BACKEND
    if (x11_backend_wait(0)) *relayout = 1;
    if (x11_backend_lost() || x11_backend_close_requested()) return -1;
    return x11_backend_read_input(buf, cap);
#else
    (void)relayout;
    long n = read(STDIN_FILENO, buf, (size_t)cap);
    return n <= 0 ? -1 : (int)n;
#endif
}

#ifdef X11_BACKEND
/* What the pointer produces for the program (mouse reports, pasted text)
 * goes up to the main like typed keys: K packets of at most 255 bytes. */
static void obs_pointer_sink(const uint8_t *b, size_t n, void *ctx)
{
    int sock = *(int *)ctx;
    while (n) {
        size_t k = n > 255 ? 255 : n;
        uint8_t hdr[2] = { 'K', (uint8_t)k };
        if (write_all(sock, hdr, 2) < 0 || write_all(sock, b, k) < 0) return;
        b += k; n -= k;
    }
}
#endif

/* The time in seconds (the status key is rebuilt when a second has passed). */
static int64_t now_sec(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return ts.tv_sec;
}

/* What the status bar on an observer's terminal was last built from.  Its
 * labels are read from /proc, so it is built again only when the window
 * table changes or a second has passed, not on every frame. */
typedef struct {
    uint16_t exists, alive, bell;
    uint8_t  cur;
    int32_t  pids[10];
    int64_t  at;
} ObsStatusKey;

/* Same window table and pids?  Compared field by field: the struct has
 * padding after cur, and its bytes are not to be relied on to match. */
#ifndef X11_BACKEND
static bool obs_key_same(const ObsStatusKey *a, const ObsStatusKey *b)
{
    return a->exists == b->exists && a->alive == b->alive && a->bell == b->bell
        && a->cur == b->cur
        && memcmp(a->pids, b->pids, sizeof a->pids) == 0;
}
#endif

/* Show one frame: the cells (clipped to scr's view size) and the status
 * bar, drawn from the window table in the header: in a window by the
 * backend, on a terminal as the renderer's status row just under the cells,
 * so that a tick or a changed label costs a few bytes. */
static void obs_draw(RenderState *rs, Screen *scr, Cell **local,
                     const ObsHeader *h, int our_rows, int our_cols,
                     ObsStatusKey *key)
{
    scr->g.row       = (void **)local;   /* a view: full-size cells */
    scr->cur_row     = h->cur_row < scr->rows ? h->cur_row : scr->rows - 1;
    scr->cur_col     = h->cur_col < scr->cols ? h->cur_col : scr->cols - 1;
    scr->cur_visible = h->cur_visible;

    int   pids[MAX_WINDOWS] = {0};
    bool  exists[MAX_WINDOWS] = {false}, alive[MAX_WINDOWS] = {false}, marked[MAX_WINDOWS] = {false};
    for (int i = 0; i < MAX_WINDOWS && i < 10; i++) {
        exists[i] = (h->win_exists_mask >> i) & 1;
        alive[i]  = (h->win_alive_mask  >> i) & 1;
        marked[i] = (h->win_bell_mask   >> i) & 1;
        pids[i]   = (int)h->win_pids[i];
    }
#ifdef X11_BACKEND
    key->at = now_sec();          /* (drawn whole each time: only the minute check reads it) */
    render_screen(rs, scr);
    status_draw(our_rows, our_cols, h->cur_win, pids, exists, alive, marked);
#else
    (void)our_rows; (void)our_cols;
    ObsStatusKey now = { h->win_exists_mask, h->win_alive_mask, h->win_bell_mask,
                         h->cur_win, {0}, now_sec() };
    for (int i = 0; i < 10; i++) now.pids[i] = h->win_pids[i];
    if (rs->status_row < 0 || now.at != key->at || !obs_key_same(&now, key)) {
        Cell *row = render_status_row(rs, scr->rows);
        if (row) status_cells(row, scr->cols, h->cur_win, pids, exists, alive, marked);
        *key = now;
    }
    render_screen(rs, scr);
#endif
}

/* Shared observe loop, entered after connection handshake and size receipt.
 * Returns 0 when we disconnect or the session ends, 1 if the main
 * instance detached (takeover sentinel) and we should take over. */
int session_observe_fd(int sock, int ses_rows, int ses_cols)
{
    int our_rows, our_cols;
    obs_screen_size(&our_rows, &our_cols);

    int view_rows = (ses_rows < our_rows - 1 ? ses_rows : our_rows - 1);
    int view_cols = (ses_cols < our_cols      ? ses_cols : our_cols);

    RenderState rs;
    render_init(&rs, our_rows, our_cols);

    ObsTerm term;
    Cell **local = heap_calloc((size_t)ses_rows, sizeof(Cell *));
    Cell  *data  = heap_calloc((size_t)ses_rows * ses_cols, sizeof(Cell));
    if (!local || !data) {
        heap_free(local); heap_free(data);
        render_free(&rs);
        return -1;
    }
    for (int r = 0; r < ses_rows; r++)
        local[r] = data + r * ses_cols;
    obs_term_enter(&term);

    Screen scr;
    memset(&scr, 0, sizeof(scr));
    scr.rows        = view_rows;
    scr.cols        = view_cols;
    scr.cur_visible = 1;

    long esc_rem = -1;
    int  relayout = 0, ret = 0;

    ObsHeader last_h;
    memset(&last_h, 0, sizeof(last_h));
    ObsStatusKey status_key;
    memset(&status_key, 0, sizeof(status_key));

    for (;;) {
        /* The display changed size (or was exposed): lay the last frame
         * out again. */
#ifndef X11_BACKEND
        if (obs_winch_flag) { obs_winch_flag = 0; relayout = 1; }
#endif
        if (relayout) {
            relayout = 0;
            obs_screen_size(&our_rows, &our_cols);
            view_rows = (ses_rows < our_rows - 1 ? ses_rows : our_rows - 1);
            view_cols = (ses_cols < our_cols      ? ses_cols : our_cols);
            scr.rows  = view_rows;
            scr.cols  = view_cols;
            render_free(&rs);
#ifndef X11_BACKEND
            (void)write(STDOUT_FILENO, "\033[2J", 4);
#endif
            render_init(&rs, our_rows, our_cols);   /* (status row unclaimed: rebuilt) */
            if (last_h.rows > 0)
                obs_draw(&rs, &scr, local, &last_h, our_rows, our_cols, &status_key);
            continue;
        }

        int infd = obs_input_fd();
        struct pollfd pf[2] = { { .fd = sock, .events = POLLIN },
                                { .fd = infd, .events = POLLIN } };
        /* With no ESC pending, wake at the next minute for the clock (see the
         * end of the loop; an ESC timeout is short enough not to delay it). */
        long pr = poll(pf, 2, (int)(esc_rem >= 0 ? esc_rem : ms_to_next_minute()));
        if (pr < 0) {
            if (pr == -EINTR) continue;
            break;
        }
        /* readable: as select() had it, a hang-up or an error counts too */
        int sock_ready = pf[0].revents & (POLLIN | POLLHUP | POLLERR);
        int in_ready   = pf[1].revents & (POLLIN | POLLHUP | POLLERR);

        /* ESC timeout */
        if (esc_rem >= 0 && !in_ready) {
            InputEvent ev = input_flush_esc();
            if (ev.cmd == CMD_PASS_BYTE) {
                uint8_t pkt[3] = { 'K', 1, (uint8_t)ev.byte };
                if (write_all(sock, pkt, 3) < 0) break;
            }
            esc_rem = -1;
        }

        /* Keyboard input: run through mux FSM, send typed packets upstream */
        if (in_ready) {
            uint8_t keybuf[256];
            int n = obs_read_keys(keybuf, sizeof(keybuf), &relayout);
            if (n < 0) break;
            for (int ki = 0; ki < n; ki++) {
                InputEvent ev = input_feed(keybuf[ki]);
                if (!input_esc_pending()) esc_rem = -1;
                else if (esc_rem < 0)     esc_rem = ESC_TIMEOUT_MS;

                uint8_t pkt[3];
                switch (ev.cmd) {
                case CMD_PASS_BYTE:
                    pkt[0] = 'K'; pkt[1] = 1; pkt[2] = (uint8_t)ev.byte;
                    if (write_all(sock, pkt, 3) < 0) goto done;
                    break;
                case CMD_PASS_TWO:
                    pkt[0] = 'K'; pkt[1] = 2;
                    if (write_all(sock, pkt, 2) < 0) goto done;
                    pkt[0] = ev.byte;       /* ESC, ... */
                    pkt[1] = ev.byte2;      /* ... and the byte after it */
                    if (write_all(sock, pkt, 2) < 0) goto done;
                    break;
                case CMD_SELECT_WINDOW:
                    pkt[0] = 'W'; pkt[1] = (uint8_t)ev.arg;
                    if (write_all(sock, pkt, 2) < 0) goto done;
                    break;
                case CMD_QUIT:
                case CMD_DETACH:
                    goto done;
                case CMD_NONE:
                    break;
                default:
                    pkt[0] = 'C'; pkt[1] = (uint8_t)ev.cmd; pkt[2] = (uint8_t)ev.arg;
                    if (write_all(sock, pkt, 3) < 0) goto done;
                    break;
                }
            }
        }

#ifdef X11_BACKEND
        /* Pointer events: for the program, as the report the main's
         * displayed program asked for (the frame header says which), or
         * else text selection, copy and paste (see x11_backend.c). */
        if (x11_backend_paste_key() && last_h.rows > 0)       /* Shift+Insert, Ctrl+V */
            xscr_paste((last_h.mouse >> 4) & 1, obs_pointer_sink, &sock);
        if (last_h.rows > 0)            /* (there is nothing on screen before the first frame) */
            xscr_pointer(&scr, last_h.mouse & 3, (last_h.mouse >> 2) & 3,
                                (last_h.mouse >> 4) & 1, view_rows, view_cols,
                                obs_pointer_sink, &sock);
#endif

        bool fresh = false;            /* a new frame to draw */

        /* Incoming frame */
        if (sock_ready) {
            if (read_all(sock, &last_h, sizeof(last_h)) < 0 || last_h.rows == 0) break;
            if (last_h.rows == -1) {
                /* Takeover sentinel: main session is becoming a daemon.
                 * Leave the observe loop so the caller can re-attach. */
                ret = 1;
                goto done;
            }
            ObsHeader h = last_h;

            /* Session resized: reallocate and re-init */
            if (h.rows != ses_rows || h.cols != ses_cols) {
                heap_free(local); heap_free(data);
                ses_rows  = (int)h.rows;
                ses_cols  = (int)h.cols;
                view_rows = (ses_rows < our_rows - 1 ? ses_rows : our_rows - 1);
                view_cols = (ses_cols < our_cols      ? ses_cols : our_cols);
                local = heap_calloc((size_t)ses_rows, sizeof(Cell *));
                data  = heap_calloc((size_t)ses_rows * ses_cols, sizeof(Cell));
                if (!local || !data) { heap_free(local); heap_free(data); local = NULL; data = NULL; goto done; }
                for (int r = 0; r < ses_rows; r++)
                    local[r] = data + r * ses_cols;
                scr.rows = view_rows;
                scr.cols = view_cols;
                render_free(&rs);
#ifndef X11_BACKEND
                (void)write(STDOUT_FILENO, "\033[2J", 4);   /* a smaller session leaves old rows */
#endif
                render_init(&rs, our_rows, our_cols);
            }

            size_t row_bytes = (size_t)ses_cols * sizeof(Cell);
            for (int r = 0; r < (int)h.rows; r++)
                if (read_all(sock, local[r], row_bytes) < 0) goto done;

            /* A status bar sent by an older server: not needed, but it is in
             * the stream, so it is skipped. */
            for (uint16_t left = h.status_len; left > 0; ) {
                char skip[64];
                uint16_t k = left < sizeof(skip) ? left : (uint16_t)sizeof(skip);
                if (read_all(sock, skip, k) < 0) goto done;
                left = (uint16_t)(left - k);
            }

#ifdef X11_BACKEND
            (void)xscr_selection_drop();   /* (the frame is drawn below) */
#endif
            fresh = true;
#ifdef X11_BACKEND
            x11_backend_mouse_select((h.mouse & 3) < 2 ? 2 : (h.mouse & 3));
#endif
        }

        /* Draw a new frame, or the last one again if the minute has changed
         * since the status bar was built: the clock does not wait for the live
         * instance.  (32-bit divides: the i386 and ARM builds have no 64-bit one.) */
        if (fresh || (last_h.rows > 0 &&
                      (uint32_t)status_key.at / 60 != (uint32_t)now_sec() / 60))
            obs_draw(&rs, &scr, local, &last_h, our_rows, our_cols, &status_key);
    }

done:
#ifdef X11_BACKEND
    xscr_pointer_release();      /* `sock` is about to go out of scope */
#endif
    obs_term_leave(&term);
    heap_free(local);
    heap_free(data);
    render_free(&rs);
    return ret;
}


int session_observe(void)
{
    /* close-on-exec: the programs of the windows must not inherit it */
    long s = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (s < 0) { perr("mux: socket", (int)-s); return (int)s; }
    int sock = (int)s;

    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    strlcpy(addr.sun_path, MUX_SOCKET_PATH, sizeof(addr.sun_path));

    long r = connect(sock, (struct sockaddr *)&addr, sizeof(addr));
    if (r < 0) {
        perr("mux: connect", (int)-r); close(sock); return (int)r;
    }

    uint8_t q = '?';
    int e = write_all(sock, &q, 1);
    if (e < 0) { perr("mux: write", -e); close(sock); return e; }
    uint8_t qr = 0;
    if (read_all(sock, &qr, 1) < 0 || qr != 'L') {
        warn("mux observe: not a live session\n"); close(sock); return -1;
    }

    uint8_t otype = SESSION_TYPE_OBSERVE;
    if (write_all(sock, &otype, 1) < 0) { close(sock); return -1; }

    int16_t sr, sc;
    if (read_all(sock, &sr, 2) < 0 || read_all(sock, &sc, 2) < 0) {
        warn("mux observe: failed to receive session size\n");
        close(sock); return -1;
    }

    int ret = session_observe_fd(sock, (int)sr, (int)sc);
    close(sock);
    return ret;
}

/*
 * Called by the old-live instance when it receives SESSION_TYPE_TAKEOVER.
 * Sends full session state + PTY fds + session socket to the new main,
 * reads back the new main's terminal size.
 * Returns 0 on success; obs_fd_out is the open channel to observe over.
 */
int session_do_takeover(int conn, int session_sock,
                        Window *wins[], int cur,
                        int *obs_fd_out, int *rows_out, int *cols_out)
{
    TRY(send_session(conn, wins, cur));

    uint8_t ack = 0;
    read_all(conn, &ack, 1);

    TRY(send_fds(conn, &session_sock, 1));

    int16_t nr = 0, nc = 0;
    TRY(read_all(conn, &nr, 2));
    TRY(read_all(conn, &nc, 2));

    *obs_fd_out = conn;
    *rows_out   = (int)nr;
    *cols_out   = (int)nc;
    return 0;
}

int session_become_observer(int conn, int rows, int cols)
{
#ifndef X11_BACKEND
    (void)write(STDOUT_FILENO, "\033[?25h\033[?1049l", 14);
#endif
    int ret = session_observe_fd(conn, rows, cols);
    close(conn);
    return ret;   /* 1 = takeover sentinel received */
}
