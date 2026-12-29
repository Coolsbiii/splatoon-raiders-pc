// spr-direct-bridge: standalone sandboxed UDP helper for SPR Recomp's direct connection transport.
// Runs only with --spr-ipc, speaks direct_proto.h + steam_bridge_proto.h over private non-inheritable pipe copies,
// opens one IPv4 UDP socket, applies OS sandboxing before reading any packet, and drives direct_core.h on one thread.
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <mswsock.h>
#include <windows.h>
#include <bcrypt.h>
#include <fcntl.h>
#include <io.h>
#ifndef SIO_UDP_CONNRESET
#define SIO_UDP_CONNRESET _WSAIOW(IOC_VENDOR, 12)
#endif
#ifndef SIO_UDP_NETRESET
#define SIO_UDP_NETRESET _WSAIOW(IOC_VENDOR, 15)
#endif
#ifndef WSA_FLAG_NO_HANDLE_INHERIT
#define WSA_FLAG_NO_HANDLE_INHERIT 0x80
#endif
#ifndef MSG_TRUNC
#define MSG_TRUNC 0x0100
#endif
#else
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <sys/random.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>
#ifndef IP_PMTUDISC_PROBE
#define IP_PMTUDISC_PROBE 3
#endif
#ifndef DNR_CLOSE_RANGE
#define DNR_CLOSE_RANGE 436
#endif
#endif

#include <limits.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "direct_core.h"
#include "direct_route.h"
#include "direct_sandbox.h"

enum {
    SOCK_BUF_BYTES    = 512 * 1024,
    MAX_IN_PER_ROUND  = 32,
    MAX_NET_PER_ROUND = 64,
    IN_QUEUE_CAP      = 128,
    IN_CTRL_RESERVE   = 16,
    OUT_QUEUE_CAP     = 128,
    OUT_CTRL_RESERVE  = 32,
    QUIT_TIMEOUT_MS   = 300,
    PIPE_BLOCK_MS     = 5000,
    OUT_FLUSH_MS      = 250,
    SOCK_FAIL_COUNT   = 16,
    PACKET_RETRY      = 2,   // first byte of a packet, PROTOCOL.md
    SOCK_FAIL_SPAN_MS = 10000
};

typedef struct {
    uint16_t type;
    uint32_t len;
    uint8_t data[SPRB_FRAME_MAX];
} FrameSlot;

// Frames that hold a whole invitation. Their copies in the queues and buffers are cleared once they are used.
static int holds_invite(uint16_t type) { return type == SPRD_INVITE || type == SPRD_JOIN; }

static void slot_used(FrameSlot *s) {
    if (holds_invite(s->type)) sprd_wipe(s->data, sizeof s->data);
}

// ---- sleep-counting monotonic clock (never 0)

static uint64_t monotonic_ms(void) {
#ifdef _WIN32
    // QPC provides 1 ms precision; GetTickCount64 is guaranteed by Windows to include sleep/hibernation time.
    // Folding any > 1 s GetTickCount64 jump over QPC guarantees invitations still expire across sleep on all hardware.
    static SRWLOCK clock_lock = SRWLOCK_INIT;
    static uint64_t freq, last_qpc_ms, last_tick_ms, sleep_bias_ms;
    static int inited;
    AcquireSRWLockExclusive(&clock_lock);
    LARGE_INTEGER t;
    if (!inited) {
        LARGE_INTEGER f;
        QueryPerformanceFrequency(&f);
        freq = f.QuadPart > 0 ? (uint64_t)f.QuadPart : 1000u;
        QueryPerformanceCounter(&t);
        uint64_t q = (uint64_t)t.QuadPart;
        last_qpc_ms = (q / freq) * 1000u + ((q % freq) * 1000u) / freq;
        last_tick_ms = GetTickCount64();
        inited = 1;
    }
    QueryPerformanceCounter(&t);
    uint64_t q = (uint64_t)t.QuadPart;
    uint64_t qpc_ms = (q / freq) * 1000u + ((q % freq) * 1000u) / freq;
    uint64_t tick_ms = GetTickCount64();
    uint64_t dq = qpc_ms >= last_qpc_ms ? qpc_ms - last_qpc_ms : 0;
    uint64_t dt = tick_ms >= last_tick_ms ? tick_ms - last_tick_ms : 0;
    if (dt > dq + 1000u) sleep_bias_ms += dt - dq;
    if (qpc_ms > last_qpc_ms) last_qpc_ms = qpc_ms;
    if (tick_ms > last_tick_ms) last_tick_ms = tick_ms;
    uint64_t res = last_qpc_ms + sleep_bias_ms + 1u;
    ReleaseSRWLockExclusive(&clock_lock);
    return res;
#else
    struct timespec ts;
#ifdef CLOCK_BOOTTIME
    // CLOCK_BOOTTIME includes suspend time so invitations expire while the machine (e.g., Steam Deck) sleeps.
    static int use_boottime = 1;
    if (use_boottime) {
        if (clock_gettime(CLOCK_BOOTTIME, &ts) == 0)
            return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u + 1u;
        use_boottime = 0;
    }
#endif
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) _Exit(1);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u + 1u;
#endif
}

// ---- frame parser (wraps sprd_next, plus the DIRECT_TEST sandbox probe frame in test builds only)

static int parse_game_frame(const uint8_t *buf, size_t have, SprbFrame *out) {
#ifdef DIRECT_TEST
    if (have >= SPRB_HEADER && sprb_r32(buf) == SPRB_MAGIC && sprb_r16(buf + 4) == SPRB_VERSION &&
        sprb_r16(buf + 6) == SPRD_TEST_SANDBOX_REQ) {
        uint32_t len = sprb_r32(buf + 8);
        if (len < 8 || len > 8 + 512) return SPRB_EFRAME;
        if (have - SPRB_HEADER < len) return 0;
        uint32_t plen = sprb_r32(buf + SPRB_HEADER + 4);
        if (plen != len - 8) return SPRB_EFRAME;
        out->type = SPRD_TEST_SANDBOX_REQ;
        out->len = len;
        out->body = buf + SPRB_HEADER;
        return (int)(SPRB_HEADER + len);
    }
#endif
    return sprd_next(buf, have, 0, out);
}

// ---- outbound frame queue: bounded, drops RECV_MSG first, never drops state/control frames for data

typedef struct {
    FrameSlot slots[OUT_QUEUE_CAP];
    uint32_t head;
    uint32_t count;
    uint32_t front_off;   // partial write offset on non-blocking POSIX pipe
} OutQueue;

// Removes the oldest SPRB_RECV_MSG from q (leaving the front slot untouched if partially written).
static int outq_evict_recv(OutQueue *q, int keep_front) {
    uint32_t start = keep_front ? 1u : 0u;
    for (uint32_t i = start; i < q->count; i++) {
        uint32_t idx = (q->head + i) % OUT_QUEUE_CAP;
        if (q->slots[idx].type == SPRB_RECV_MSG) {
            for (uint32_t j = i; j + 1 < q->count; j++) {
                uint32_t a = (q->head + j) % OUT_QUEUE_CAP;
                uint32_t b = (q->head + j + 1) % OUT_QUEUE_CAP;
                q->slots[a] = q->slots[b];
            }
            slot_used(&q->slots[(q->head + q->count - 1) % OUT_QUEUE_CAP]);   // its frame moved up
            q->count--;
            return 1;
        }
    }
    return 0;
}

// Returns 1 if enqueued or benignly dropped (RECV_MSG overflow), 0 if control frames filled the entire queue.
static int outq_push(OutQueue *q, const uint8_t *frame, uint32_t len, int keep_front) {
    if (!frame || len < SPRB_HEADER || len > SPRB_FRAME_MAX) return 1;
    uint16_t type = sprb_r16(frame + 6);
    int is_data = (type == SPRB_RECV_MSG);
    if (is_data) {
        if (q->count >= OUT_QUEUE_CAP - OUT_CTRL_RESERVE) return 1;
    } else if (q->count >= OUT_QUEUE_CAP) {
        if (!outq_evict_recv(q, keep_front)) return 0;
    }
    uint32_t tail = (q->head + q->count) % OUT_QUEUE_CAP;
    q->slots[tail].type = type;
    q->slots[tail].len = len;
    memcpy(q->slots[tail].data, frame, len);
    q->count++;
    return 1;
}

// ---- program state

typedef struct {
    DirectCore *core;
    DirectSandboxInfo sandbox;
    int sandbox_applied;

    // Network socket (opened once in io_open)
#ifdef _WIN32
    SOCKET sock;
    WSAEVENT sock_ev;
    int wsa_started;
    LPFN_WSARECVMSG wsa_recvmsg;
    LPFN_WSASENDMSG wsa_sendmsg;
#else
    int sock;
#endif
    int sock_open;
    int sock_bound;   // 1 after bind() (host) or first sendto() (friend), before which Windows recvfrom returns WSAEINVAL
    int has_peer;
    DirectAddr peer;
    int pktinfo_ok;
    int in_rx;
    DirectAddr rx_from;
    DirectLocal rx_local;
    DirectRouteTable routes;

    int fatal_sock;
    uint32_t sock_err_streak;
    uint64_t sock_err_since;

    // Fatal / shutdown flags
    int fatal_random;
    int pipe_blocked;
    int quitting;
    uint64_t quit_deadline;

#ifdef _WIN32
    HANDLE priv_in;
    HANDLE priv_out;
    HANDLE wake_ev;
    HANDLE reader_th;
    HANDLE writer_th;

    SRWLOCK in_lock;
    CONDITION_VARIABLE in_space_cv;
    FrameSlot in_q[IN_QUEUE_CAP];
    uint32_t in_head;
    uint32_t in_count;
    int in_eof;

    SRWLOCK out_lock;
    CONDITION_VARIABLE out_cv;
    OutQueue out_q;
    int out_stop;
    int out_failed;
    int out_writing;
    uint64_t out_write_started;
#else
    int priv_in;
    int priv_out;
    uint8_t in_buf[2 * SPRB_FRAME_MAX];
    size_t in_have;
    int in_eof;

    OutQueue out_q;
    int out_failed;
    uint64_t out_blocked_since;
#endif
} Bridge;

// ---- private pipe setup (plus closing inherited descriptors on Linux)

#ifndef _WIN32
static int move_fd_cloexec(int from, int to) {
    if (from == to) {
        if (fcntl(to, F_SETFD, FD_CLOEXEC) < 0) return 0;
        return 1;
    }
    if (dup2(from, to) < 0) return 0;
    if (fcntl(to, F_SETFD, FD_CLOEXEC) < 0) return 0;
    close(from);
    return 1;
}

static void close_inherited_from(int first_fd) {
    if (syscall(DNR_CLOSE_RANGE, (unsigned int)first_fd, ~0U, 0U) == 0) return;
    int limit = 1024;
    struct rlimit rl;
    if (getrlimit(RLIMIT_NOFILE, &rl) == 0 && rl.rlim_cur != RLIM_INFINITY) {
        if (rl.rlim_cur > 65536) limit = 65536;
        else if ((int)rl.rlim_cur > limit) limit = (int)rl.rlim_cur;
    }
    for (int fd = first_fd; fd < limit; fd++) close(fd);
}
#endif

static int setup_pipes(Bridge *b) {
#ifdef _WIN32
    if (_setmode(_fileno(stdin), _O_BINARY) == -1 || _setmode(_fileno(stdout), _O_BINARY) == -1) return 0;
    HANDLE raw_in = (HANDLE)_get_osfhandle(_fileno(stdin));
    HANDLE raw_out = (HANDLE)_get_osfhandle(_fileno(stdout));
    if (raw_in == INVALID_HANDLE_VALUE || raw_out == INVALID_HANDLE_VALUE) return 0;

    HANDLE self = GetCurrentProcess();
    if (!DuplicateHandle(self, raw_in, self, &b->priv_in, 0, FALSE, DUPLICATE_SAME_ACCESS)) return 0;
    if (!DuplicateHandle(self, raw_out, self, &b->priv_out, 0, FALSE, DUPLICATE_SAME_ACCESS)) {
        CloseHandle(b->priv_in);
        b->priv_in = INVALID_HANDLE_VALUE;
        return 0;
    }

    int nul_in = _open("NUL", _O_RDONLY | _O_BINARY);
    int nul_out = _open("NUL", _O_WRONLY | _O_BINARY);
    if (nul_in < 0 || nul_out < 0) {
        if (nul_in >= 0) _close(nul_in);
        if (nul_out >= 0) _close(nul_out);
        return 0;
    }
    int ok = _dup2(nul_in, _fileno(stdin)) == 0 && _dup2(nul_out, _fileno(stdout)) == 0 &&
             _dup2(nul_out, _fileno(stderr)) == 0;
    _close(nul_in);
    _close(nul_out);
    return ok;
#else
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = SIG_IGN;
    // Steam's "Exit game" and a console's Ctrl+C reach the game and its helper together. The game still has to tell the
    // other players that it leaves, so only the end of its pipe ends the helper.
    if (sigaction(SIGPIPE, &sa, NULL) != 0 || sigaction(SIGTERM, &sa, NULL) != 0 || sigaction(SIGINT, &sa, NULL) != 0 ||
        sigaction(SIGHUP, &sa, NULL) != 0)
        return 0;

    // Duplicate stdin/stdout above fd 4 first so any inherited descriptors on fds 3..4 are safely cleared.
    int tmp_in = fcntl(STDIN_FILENO, F_DUPFD_CLOEXEC, 5);
    int tmp_out = fcntl(STDOUT_FILENO, F_DUPFD_CLOEXEC, 5);
    if (tmp_in < 0 || tmp_out < 0) return 0;

    int nul_in = open("/dev/null", O_RDONLY | O_CLOEXEC);
    int nul_out = open("/dev/null", O_WRONLY | O_CLOEXEC);
    if (nul_in < 0 || nul_out < 0) {
        if (nul_in >= 0) close(nul_in);
        if (nul_out >= 0) close(nul_out);
        close(tmp_in);
        close(tmp_out);
        return 0;
    }
    int ok = dup2(nul_in, STDIN_FILENO) >= 0 && dup2(nul_out, STDOUT_FILENO) >= 0 &&
             dup2(nul_out, STDERR_FILENO) >= 0;
    close(nul_in);
    close(nul_out);
    if (!ok) {
        close(tmp_in);
        close(tmp_out);
        return 0;
    }

    // Place private pipe copies at fds 3 and 4, then close every descriptor from 5 up.
    if (!move_fd_cloexec(tmp_in, 3) || !move_fd_cloexec(tmp_out, 4)) return 0;
    close_inherited_from(5);
    b->priv_in = 3;
    b->priv_out = 4;

    int fl_in = fcntl(b->priv_in, F_GETFL, 0);
    int fl_out = fcntl(b->priv_out, F_GETFL, 0);
    if (fl_in < 0 || fl_out < 0 || fcntl(b->priv_in, F_SETFL, fl_in | O_NONBLOCK) < 0 ||
        fcntl(b->priv_out, F_SETFL, fl_out | O_NONBLOCK) < 0)
        return 0;
    return 1;
#endif
}

// ---- outbound pipe enqueue & flush

static void send_frame_to_game(Bridge *b, const uint8_t *p, uint32_t len) {
#ifdef _WIN32
    AcquireSRWLockExclusive(&b->out_lock);
    if (!b->out_failed && !b->out_stop) {
        if (!outq_push(&b->out_q, p, len, 0))
            b->out_failed = 1;
        WakeConditionVariable(&b->out_cv);
    }
    ReleaseSRWLockExclusive(&b->out_lock);
#else
    if (b->out_failed) return;
    if (!outq_push(&b->out_q, p, len, b->out_q.front_off != 0)) {
        b->out_failed = 1;
        return;
    }
#endif
}

static void emit_error_frame(Bridge *b, uint32_t code) {
    uint8_t out[SPRB_FRAME_MAX];
    uint32_t n = sprb_put_error(out, code);
    if (n) send_frame_to_game(b, out, n);
}

#ifdef _WIN32
static DWORD WINAPI reader_thread_main(LPVOID arg) {
    Bridge *b = arg;
    uint8_t buf[2 * SPRB_FRAME_MAX];
    size_t have = 0;
    int invite = 0;

    for (;;) {
        DWORD got = 0;
        if (!ReadFile(b->priv_in, buf + have, (DWORD)(sizeof buf - have), &got, NULL) || got == 0)
            break;
        have += (size_t)got;

        size_t at = 0;
        SprbFrame f;
        int r = 0;
        while ((r = parse_game_frame(buf + at, have - at, &f)) > 0) {
            if (f.len > sizeof b->in_q[0].data) { r = SPRB_EFRAME; break; }
            int is_data = (f.type == SPRB_SEND_UNRELIABLE);
            invite |= holds_invite(f.type);
            AcquireSRWLockExclusive(&b->in_lock);
            if (is_data) {
                if (b->in_count < IN_QUEUE_CAP - IN_CTRL_RESERVE) {
                    uint32_t tail = (b->in_head + b->in_count) % IN_QUEUE_CAP;
                    b->in_q[tail].type = f.type;
                    b->in_q[tail].len = f.len;
                    if (f.len) memcpy(b->in_q[tail].data, f.body, f.len);
                    b->in_count++;
                }
            } else {
                while (b->in_count >= IN_QUEUE_CAP)
                    SleepConditionVariableSRW(&b->in_space_cv, &b->in_lock, INFINITE, 0);
                uint32_t tail = (b->in_head + b->in_count) % IN_QUEUE_CAP;
                b->in_q[tail].type = f.type;
                b->in_q[tail].len = f.len;
                if (f.len) memcpy(b->in_q[tail].data, f.body, f.len);
                b->in_count++;
            }
            ReleaseSRWLockExclusive(&b->in_lock);
            SetEvent(b->wake_ev);
            at += (size_t)r;
        }
        if (r < 0) break;
        if (at) {
            memmove(buf, buf + at, have - at);
            have -= at;
            if (invite || have) sprd_wipe(buf + have, at);   // what is left can be the start of an invitation
            invite = 0;
        }
    }

    sprd_wipe(buf, sizeof buf);
    AcquireSRWLockExclusive(&b->in_lock);
    b->in_eof = 1;
    ReleaseSRWLockExclusive(&b->in_lock);
    SetEvent(b->wake_ev);
    return 0;
}

static DWORD WINAPI writer_thread_main(LPVOID arg) {
    Bridge *b = arg;
    FrameSlot cur;

    for (;;) {
        AcquireSRWLockExclusive(&b->out_lock);
        while (b->out_q.count == 0 && !b->out_stop && !b->out_failed)
            SleepConditionVariableSRW(&b->out_cv, &b->out_lock, INFINITE, 0);
        if (b->out_failed || (b->out_q.count == 0 && b->out_stop)) {
            ReleaseSRWLockExclusive(&b->out_lock);
            return 0;
        }
        cur = b->out_q.slots[b->out_q.head];
        slot_used(&b->out_q.slots[b->out_q.head]);
        b->out_q.head = (b->out_q.head + 1) % OUT_QUEUE_CAP;
        b->out_q.count--;
        b->out_writing = 1;
        b->out_write_started = monotonic_ms();
        ReleaseSRWLockExclusive(&b->out_lock);

        uint32_t sent = 0;
        int ok = 1;
        while (sent < cur.len) {
            DWORD put = 0;
            if (!WriteFile(b->priv_out, cur.data + sent, cur.len - sent, &put, NULL) || put == 0) {
                ok = 0;
                break;
            }
            sent += (uint32_t)put;
            // Progress was made; refresh the block timer in case of large partial writes.
            AcquireSRWLockExclusive(&b->out_lock);
            b->out_write_started = monotonic_ms();
            ReleaseSRWLockExclusive(&b->out_lock);
        }
        slot_used(&cur);

        AcquireSRWLockExclusive(&b->out_lock);
        b->out_writing = 0;
        b->out_write_started = 0;
        if (!ok) {
            b->out_failed = 1;
            ReleaseSRWLockExclusive(&b->out_lock);
            SetEvent(b->wake_ev);
            return 0;
        }
        ReleaseSRWLockExclusive(&b->out_lock);
    }
}
#else
static void flush_pipe_out(Bridge *b, uint64_t now) {
    if (b->out_failed) return;
    while (b->out_q.count > 0) {
        FrameSlot *front = &b->out_q.slots[b->out_q.head];
        ssize_t n = write(b->priv_out, front->data + b->out_q.front_off, front->len - b->out_q.front_off);
        if (n > 0) {
            b->out_blocked_since = 0;
            b->out_q.front_off += (uint32_t)n;
            if (b->out_q.front_off >= front->len) {
                slot_used(front);
                b->out_q.head = (b->out_q.head + 1) % OUT_QUEUE_CAP;
                b->out_q.count--;
                b->out_q.front_off = 0;
            }
        } else if (n < 0 && errno == EINTR) {
            continue;
        } else if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            if (!b->out_blocked_since) b->out_blocked_since = now;
            break;
        } else {
            b->out_failed = 1;
            break;
        }
    }
    if (b->out_q.count == 0) b->out_blocked_since = 0;
}
#endif

// ---- socket helpers

static void close_socket(Bridge *b) {
#ifdef _WIN32
    if (b->sock != INVALID_SOCKET) {
        closesocket(b->sock);
        b->sock = INVALID_SOCKET;
    }
    if (b->sock_ev != WSA_INVALID_EVENT) {
        WSACloseEvent(b->sock_ev);
        b->sock_ev = WSA_INVALID_EVENT;
    }
    b->wsa_recvmsg = NULL;
    b->wsa_sendmsg = NULL;
#else
    if (b->sock >= 0) {
        close(b->sock);
        b->sock = -1;
    }
#endif
    b->sock_open = 0;
    b->sock_bound = 0;
    b->pktinfo_ok = 0;
}

static void record_sock_success(Bridge *b) {
    b->sock_err_streak = 0;
    b->sock_err_since = 0;
}

static void record_sock_error(Bridge *b, int err, uint64_t now) {
#ifdef _WIN32
    switch (err) {
    case WSAEWOULDBLOCK:
    case WSAEINTR:
    case WSAECONNRESET:
    case WSAENETRESET:
    case WSAEMSGSIZE:
    case WSAENOBUFS:
    case WSAEHOSTUNREACH:
    case WSAENETUNREACH:
    case WSAEHOSTDOWN:
        return;
    case WSAEINVAL:
        if (!b->sock_bound) return;
        break;
    case WSAENOTSOCK:
    case WSANOTINITIALISED:
        b->fatal_sock = 1;
        return;
    // WSAENETDOWN, WSAEADDRNOTAVAIL, WSAEACCES, etc. tolerate ~10 s of failures without a single success.
    default:
        break;
    }
#else
    switch (err) {
    case EAGAIN:
#if defined(EWOULDBLOCK) && EWOULDBLOCK != EAGAIN
    case EWOULDBLOCK:
#endif
    case EINTR:
    case ECONNREFUSED:
    case EMSGSIZE:
    case ENOBUFS:
    case ENOMEM:
    case EHOSTUNREACH:
    case ENETUNREACH:
    case EHOSTDOWN:
        return;
    case EBADF:
    case ENOTSOCK:
        b->fatal_sock = 1;
        return;
    // ENETDOWN, EADDRNOTAVAIL, EACCES, EPERM, etc. tolerate ~10 s of failures without a single success.
    default:
        break;
    }
#endif
    if (!b->sock_err_since) b->sock_err_since = now;
    b->sock_err_streak++;
    if (b->sock_err_streak >= SOCK_FAIL_COUNT && now - b->sock_err_since >= SOCK_FAIL_SPAN_MS)
        b->fatal_sock = 1;
}

static void set_sock_buf(Bridge *b, int opt) {
    int want = SOCK_BUF_BYTES;
    int have = 0;
#ifdef _WIN32
    int len = sizeof have;
    if (getsockopt(b->sock, SOL_SOCKET, opt, (char *)&have, &len) == 0 && have >= want) return;
    (void)setsockopt(b->sock, SOL_SOCKET, opt, (const char *)&want, sizeof want);
#else
    socklen_t len = sizeof have;
    if (getsockopt(b->sock, SOL_SOCKET, opt, &have, &len) == 0 && have >= want) return;
    (void)setsockopt(b->sock, SOL_SOCKET, opt, &want, sizeof want);
#endif
}

// ---- DirectIo callbacks

static int io_open(void *user, uint16_t port, const DirectAddr *peer) {
    Bridge *b = user;
    if (b->sock_open) return SPRD_ERR_SOCKET;
    if (!peer && !port) return SPRD_ERR_SOCKET;
    direct_route_init(&b->routes);

#ifdef _WIN32
    SOCKET s = WSASocketW(AF_INET, SOCK_DGRAM, IPPROTO_UDP, NULL, 0, WSA_FLAG_NO_HANDLE_INHERIT);
    if (s == INVALID_SOCKET) return SPRD_ERR_SOCKET;

    u_long nonblock = 1;
    if (ioctlsocket(s, FIONBIO, &nonblock) != 0) {
        closesocket(s);
        return SPRD_ERR_SOCKET;
    }

    // Prevent ICMP Port Unreachable / Net Reset from poisoning subsequent recv calls.
    BOOL off = FALSE;
    DWORD got = 0;
    (void)WSAIoctl(s, SIO_UDP_CONNRESET, &off, sizeof off, NULL, 0, &got, NULL, NULL);
    (void)WSAIoctl(s, SIO_UDP_NETRESET, &off, sizeof off, NULL, 0, &got, NULL, NULL);

    DWORD df = 1;
    (void)setsockopt(s, IPPROTO_IP, IP_DONTFRAGMENT, (const char *)&df, sizeof df);

    if (!peer) {
        DWORD excl = 1;
        if (setsockopt(s, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, (const char *)&excl, sizeof excl) != 0) {
            closesocket(s);
            return SPRD_ERR_SOCKET;
        }
        SOCKADDR_IN a;
        memset(&a, 0, sizeof a);
        a.sin_family = AF_INET;
        a.sin_port = htons(port);
#ifdef DIRECT_TEST
        // Test builds bind loopback only so Windows Firewall does not prompt the developer.
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
#else
        a.sin_addr.s_addr = htonl(INADDR_ANY);
#endif
        if (bind(s, (SOCKADDR *)&a, sizeof a) != 0) {
            int e = WSAGetLastError();
            closesocket(s);
            return (e == WSAEADDRINUSE || e == WSAEACCES) ? SPRD_ERR_PORT_USED : SPRD_ERR_SOCKET;
        }
        b->sock_bound = 1;
        b->has_peer = 0;

        // Acquire WSARecvMsg / WSASendMsg pointers before the sandbox closes down dynamic loading.
        DWORD on = 1;
        GUID g_rx = WSAID_WSARECVMSG;
        GUID g_tx = WSAID_WSASENDMSG;
        LPFN_WSARECVMSG fn_rx = NULL;
        LPFN_WSASENDMSG fn_tx = NULL;
        if (setsockopt(s, IPPROTO_IP, IP_PKTINFO, (const char *)&on, sizeof on) == 0 &&
            WSAIoctl(s, SIO_GET_EXTENSION_FUNCTION_POINTER, &g_rx, sizeof g_rx, &fn_rx, sizeof fn_rx, &got, NULL, NULL) == 0 &&
            WSAIoctl(s, SIO_GET_EXTENSION_FUNCTION_POINTER, &g_tx, sizeof g_tx, &fn_tx, sizeof fn_tx, &got, NULL, NULL) == 0 &&
            fn_rx && fn_tx) {
            b->wsa_recvmsg = fn_rx;
            b->wsa_sendmsg = fn_tx;
            b->pktinfo_ok = 1;
        }
    } else {
        // Friend: no explicit bind so Windows has no reason to show a firewall prompt.
        b->sock_bound = 0;
        b->has_peer = 1;
        b->peer = *peer;
        b->pktinfo_ok = 0;
    }

    WSAEVENT ev = WSACreateEvent();
    if (ev == WSA_INVALID_EVENT || WSAEventSelect(s, ev, FD_READ) != 0) {
        if (ev != WSA_INVALID_EVENT) WSACloseEvent(ev);
        closesocket(s);
        return SPRD_ERR_SOCKET;
    }

    b->sock = s;
    b->sock_ev = ev;
    b->sock_open = 1;
    set_sock_buf(b, SO_RCVBUF);
    set_sock_buf(b, SO_SNDBUF);
#else
    int s = socket(AF_INET, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, IPPROTO_UDP);
    if (s < 0) return SPRD_ERR_SOCKET;

    int pmtu = IP_PMTUDISC_PROBE;
    (void)setsockopt(s, IPPROTO_IP, IP_MTU_DISCOVER, &pmtu, sizeof pmtu);

    if (!peer) {
        struct sockaddr_in a;
        memset(&a, 0, sizeof a);
        a.sin_family = AF_INET;
        a.sin_port = htons(port);
#ifdef DIRECT_TEST
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
#else
        a.sin_addr.s_addr = htonl(INADDR_ANY);
#endif
        if (bind(s, (struct sockaddr *)&a, sizeof a) != 0) {
            int e = errno;
            close(s);
            return e == EADDRINUSE ? SPRD_ERR_PORT_USED : SPRD_ERR_SOCKET;
        }
        b->sock_bound = 1;
        b->has_peer = 0;

        int on = 1;
        if (setsockopt(s, IPPROTO_IP, IP_PKTINFO, &on, sizeof on) == 0)
            b->pktinfo_ok = 1;
    } else {
        b->sock_bound = 0;
        b->has_peer = 1;
        b->peer = *peer;
        b->pktinfo_ok = 0;
    }

    b->sock = s;
    b->sock_open = 1;
    set_sock_buf(b, SO_RCVBUF);
    set_sock_buf(b, SO_SNDBUF);
#endif

    // Apply OS sandbox after the socket is open and before any network packet is read.
    if (!direct_sandbox_apply(&b->sandbox)) {
        close_socket(b);
        return SPRD_ERR_SANDBOX;
    }
    b->sandbox_applied = 1;
    return 0;
}

// Returns 1 if sent (or benign EAGAIN/WSAEWOULDBLOCK), 0 if pktinfo send failed and caller should fall back to sendto.
static int send_with_pktinfo(Bridge *b, const struct sockaddr_in *dst, const DirectLocal *local,
                             const uint8_t *p, size_t len) {
    if (!b->pktinfo_ok || !local || !local->valid || !local->local_addr) return 0;
#ifdef _WIN32
    if (!b->wsa_sendmsg || WSA_CMSG_SPACE(sizeof(IN_PKTINFO)) > 128) return 0;
    WSABUF wbuf;
    wbuf.len = (ULONG)len;
    wbuf.buf = (CHAR *)(uintptr_t)p;
    union {
        WSACMSGHDR hdr;
        uint8_t bytes[128];
    } cbuf;
    memset(&cbuf, 0, sizeof cbuf);

    WSAMSG msg;
    memset(&msg, 0, sizeof msg);
    msg.name = (LPSOCKADDR)(uintptr_t)dst;
    msg.namelen = (INT)sizeof *dst;
    msg.lpBuffers = &wbuf;
    msg.dwBufferCount = 1;
    msg.Control.buf = (CHAR *)cbuf.bytes;
    msg.Control.len = (ULONG)WSA_CMSG_SPACE(sizeof(IN_PKTINFO));

    WSACMSGHDR *cm = WSA_CMSG_FIRSTHDR(&msg);
    if (!cm) return 0;
    cm->cmsg_level = IPPROTO_IP;
    cm->cmsg_type = IP_PKTINFO;
    cm->cmsg_len = WSA_CMSG_LEN(sizeof(IN_PKTINFO));
    IN_PKTINFO pi;
    memset(&pi, 0, sizeof pi);
    pi.ipi_addr.s_addr = htonl(local->local_addr);
    pi.ipi_ifindex = (ULONG)local->ifindex;
    memcpy(WSA_CMSG_DATA(cm), &pi, sizeof pi);

    DWORD sent = 0;
    if (b->wsa_sendmsg(b->sock, &msg, 0, &sent, NULL, NULL) == 0) {
        b->sock_bound = 1;
        record_sock_success(b);
        return 1;
    }
    if (WSAGetLastError() == WSAEWOULDBLOCK) {
        b->sock_bound = 1;
        return 1;
    }
    return 0;
#else
    if (CMSG_SPACE(sizeof(struct in_pktinfo)) > 128) return 0;
    struct iovec iov;
    iov.iov_base = (void *)(uintptr_t)p;
    iov.iov_len = len;
    union {
        struct cmsghdr hdr;
        uint8_t bytes[128];
    } cbuf;
    memset(&cbuf, 0, sizeof cbuf);

    struct msghdr msg;
    memset(&msg, 0, sizeof msg);
    msg.msg_name = (void *)(uintptr_t)dst;
    msg.msg_namelen = sizeof *dst;
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;
    msg.msg_control = cbuf.bytes;
    msg.msg_controllen = CMSG_SPACE(sizeof(struct in_pktinfo));

    struct cmsghdr *cm = CMSG_FIRSTHDR(&msg);
    if (!cm) return 0;
    cm->cmsg_level = IPPROTO_IP;
    cm->cmsg_type = IP_PKTINFO;
    cm->cmsg_len = CMSG_LEN(sizeof(struct in_pktinfo));
    struct in_pktinfo pi;
    memset(&pi, 0, sizeof pi);
    pi.ipi_ifindex = local->ifindex;
    pi.ipi_spec_dst.s_addr = htonl(local->local_addr);
    pi.ipi_addr.s_addr = htonl(local->local_addr);
    memcpy(CMSG_DATA(cm), &pi, sizeof pi);

    ssize_t r = sendmsg(b->sock, &msg, 0);
    if (r >= 0) {
        b->sock_bound = 1;
        record_sock_success(b);
        return 1;
    }
    if (errno == EAGAIN || errno == EWOULDBLOCK) {
        b->sock_bound = 1;
        return 1;
    }
    return 0;
#endif
}

static void io_packet(void *user, const DirectAddr *to, const uint8_t *p, size_t len) {
    Bridge *b = user;
    if (!b->sock_open || !to || !p || len == 0 || len > DIRECT_PACKET_MAX) return;
    if (b->has_peer && (to->addr != b->peer.addr || to->port != b->peer.port)) return;

    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_port = htons(to->port);
    a.sin_addr.s_addr = htonl(to->addr);

    // Host replies leave from the local address and interface the peer wrote to; strangers never pollute the table.
    if (!b->has_peer && b->pktinfo_ok) {
        DirectLocal local = {0};
        int have_local = 0;
        if (b->in_rx && to->addr == b->rx_from.addr && to->port == b->rx_from.port && b->rx_local.valid) {
            // A RETRY goes to somebody who may never come back, it must not take a friend's place in the table.
            if (p[0] != PACKET_RETRY) direct_route_remember(&b->routes, to, &b->rx_local);
            local = b->rx_local;
            have_local = 1;
        } else {
            have_local = direct_route_lookup(&b->routes, to, &local);
        }
        if (have_local && send_with_pktinfo(b, &a, &local, p, len))
            return;
    }

#ifdef _WIN32
    int r = sendto(b->sock, (const char *)p, (int)len, 0, (const SOCKADDR *)&a, sizeof a);
    if (r >= 0) {
        b->sock_bound = 1;
        record_sock_success(b);
    } else {
        int e = WSAGetLastError();
        if (e == WSAEWOULDBLOCK) b->sock_bound = 1;
        record_sock_error(b, e, monotonic_ms());
    }
#else
    ssize_t r = sendto(b->sock, p, len, 0, (const struct sockaddr *)&a, sizeof a);
    if (r >= 0) {
        b->sock_bound = 1;
        record_sock_success(b);
    } else {
        int e = errno;
        if (e == EAGAIN || e == EWOULDBLOCK) b->sock_bound = 1;
        record_sock_error(b, e, monotonic_ms());
    }
#endif
}

static void io_frame(void *user, const uint8_t *p, uint32_t len) {
    send_frame_to_game((Bridge *)user, p, len);
}

static int io_random(void *user, void *p, size_t len) {
    Bridge *b = user;
    uint8_t *out = p;
    while (len > 0) {
#ifdef _WIN32
        ULONG chunk = len > 0x40000000u ? 0x40000000u : (ULONG)len;
        if (BCryptGenRandom(NULL, out, chunk, BCRYPT_USE_SYSTEM_PREFERRED_RNG) < 0) {
            b->fatal_random = 1;
            return 0;
        }
        out += chunk;
        len -= chunk;
#else
        ssize_t k = getrandom(out, len, 0);
        if (k < 0 && errno == EINTR) continue;
        if (k <= 0) {
            b->fatal_random = 1;
            return 0;
        }
        out += (size_t)k;
        len -= (size_t)k;
#endif
    }
    return 1;
}

// ---- DIRECT_TEST hidden sandbox probe handler

#ifdef DIRECT_TEST
static void handle_sandbox_probe(Bridge *b, const SprbFrame *f) {
    uint32_t op = sprb_r32(f->body);
    uint32_t plen = sprb_r32(f->body + 4);
    char path[513];
    if (plen > 512) plen = 512;
    if (plen) memcpy(path, f->body + 8, plen);
    path[plen] = 0;

    uint32_t blocked = 0, err_code = 0;
    direct_sandbox_probe(op, path, &blocked, &err_code);

    uint8_t out[SPRB_HEADER + 24];
    sprb_w32(out, SPRB_MAGIC);
    sprb_w16(out + 4, SPRB_VERSION);
    sprb_w16(out + 6, SPRD_TEST_SANDBOX_REP);
    sprb_w32(out + 8, 24);
    sprb_w32(out + SPRB_HEADER + 0, b->sandbox.platform);
    sprb_w32(out + SPRB_HEADER + 4, b->sandbox.wanted);
    sprb_w32(out + SPRB_HEADER + 8, b->sandbox.applied);
    sprb_w32(out + SPRB_HEADER + 12, op);
    sprb_w32(out + SPRB_HEADER + 16, blocked);
    sprb_w32(out + SPRB_HEADER + 20, err_code);
    send_frame_to_game(b, out, sizeof out);
}
#endif

// ---- main loop helpers

static void begin_quit(Bridge *b, uint64_t now) {
    if (b->quitting) return;
    b->quitting = 1;
    b->quit_deadline = now + QUIT_TIMEOUT_MS;
    direct_quit(b->core, now);
}

static void dispatch_game_frame(Bridge *b, const SprbFrame *f, uint64_t now) {
#ifdef DIRECT_TEST
    if (f->type == SPRD_TEST_SANDBOX_REQ) {
        handle_sandbox_probe(b, f);
        return;
    }
#endif
    direct_from_game(b->core, f, now);
    if (f->type == SPRB_SHUTDOWN && !b->quitting) {
        b->quitting = 1;
        b->quit_deadline = now + QUIT_TIMEOUT_MS;
    }
}

// Receives one datagram; returns byte count (> 0), 0 for EAGAIN/WSAEWOULDBLOCK, -1 for retryable error/oversize.
static int recv_one(Bridge *b, uint8_t *pkt, size_t cap, struct sockaddr_in *from_out, DirectLocal *local_out,
                    uint64_t now) {
    memset(from_out, 0, sizeof *from_out);
    memset(local_out, 0, sizeof *local_out);
#ifdef _WIN32
    if (!b->has_peer && b->pktinfo_ok && b->wsa_recvmsg) {
        WSABUF wbuf;
        wbuf.len = (ULONG)cap;
        wbuf.buf = (CHAR *)pkt;
        union {
            WSACMSGHDR hdr;
            uint8_t bytes[128];
        } cbuf;
        memset(&cbuf, 0, sizeof cbuf);

        WSAMSG msg;
        memset(&msg, 0, sizeof msg);
        msg.name = (LPSOCKADDR)from_out;
        msg.namelen = (INT)sizeof *from_out;
        msg.lpBuffers = &wbuf;
        msg.dwBufferCount = 1;
        msg.Control.buf = (CHAR *)cbuf.bytes;
        msg.Control.len = sizeof cbuf.bytes;

        DWORD got = 0;
        if (b->wsa_recvmsg(b->sock, &msg, &got, NULL, NULL) != 0) {
            int e = WSAGetLastError();
            if (e == WSAEWOULDBLOCK) return 0;
            record_sock_error(b, e, now);
            return -1;
        }
        record_sock_success(b);
        if ((msg.dwFlags & MSG_TRUNC) || got == 0 || got > DIRECT_PACKET_MAX) return -1;
        for (WSACMSGHDR *cm = WSA_CMSG_FIRSTHDR(&msg); cm; cm = WSA_CMSG_NXTHDR(&msg, cm)) {
            if (cm->cmsg_level == IPPROTO_IP && cm->cmsg_type == IP_PKTINFO &&
                cm->cmsg_len >= WSA_CMSG_LEN(sizeof(IN_PKTINFO))) {
                IN_PKTINFO pi;
                memcpy(&pi, WSA_CMSG_DATA(cm), sizeof pi);
                local_out->local_addr = ntohl(pi.ipi_addr.s_addr);
                local_out->ifindex = (uint32_t)pi.ipi_ifindex;
                local_out->valid = (local_out->local_addr != 0);
                break;
            }
        }
        return (int)got;
    }

    int al = sizeof *from_out;
    int r = recvfrom(b->sock, (char *)pkt, (int)cap, 0, (SOCKADDR *)from_out, &al);
    if (r < 0) {
        int e = WSAGetLastError();
        if (e == WSAEWOULDBLOCK) return 0;
        record_sock_error(b, e, now);
        return -1;
    }
    record_sock_success(b);
    return (r > 0 && r <= DIRECT_PACKET_MAX) ? r : -1;
#else
    if (!b->has_peer && b->pktinfo_ok) {
        struct iovec iov;
        iov.iov_base = pkt;
        iov.iov_len = cap;
        union {
            struct cmsghdr hdr;
            uint8_t bytes[128];
        } cbuf;
        memset(&cbuf, 0, sizeof cbuf);

        struct msghdr msg;
        memset(&msg, 0, sizeof msg);
        msg.msg_name = from_out;
        msg.msg_namelen = sizeof *from_out;
        msg.msg_iov = &iov;
        msg.msg_iovlen = 1;
        msg.msg_control = cbuf.bytes;
        msg.msg_controllen = sizeof cbuf.bytes;

        ssize_t r = recvmsg(b->sock, &msg, 0);
        if (r < 0) {
            int e = errno;
            if (e == EAGAIN || e == EWOULDBLOCK) return 0;
            if (e != EINTR) record_sock_error(b, e, now);
            return -1;
        }
        record_sock_success(b);
        if ((msg.msg_flags & MSG_TRUNC) || r <= 0 || r > DIRECT_PACKET_MAX) return -1;
        for (struct cmsghdr *cm = CMSG_FIRSTHDR(&msg); cm; cm = CMSG_NXTHDR(&msg, cm)) {
            if (cm->cmsg_level == IPPROTO_IP && cm->cmsg_type == IP_PKTINFO &&
                cm->cmsg_len >= CMSG_LEN(sizeof(struct in_pktinfo))) {
                struct in_pktinfo pi;
                memcpy(&pi, CMSG_DATA(cm), sizeof pi);
                uint32_t addr = ntohl(pi.ipi_spec_dst.s_addr ? pi.ipi_spec_dst.s_addr : pi.ipi_addr.s_addr);
                local_out->local_addr = addr;
                local_out->ifindex = (uint32_t)pi.ipi_ifindex;
                local_out->valid = (addr != 0);
                break;
            }
        }
        return (int)r;
    }

    socklen_t al = sizeof *from_out;
    ssize_t r = recvfrom(b->sock, pkt, cap, 0, (struct sockaddr *)from_out, &al);
    if (r < 0) {
        int e = errno;
        if (e == EAGAIN || e == EWOULDBLOCK) return 0;
        if (e != EINTR) record_sock_error(b, e, now);
        return -1;
    }
    record_sock_success(b);
    return (r > 0 && r <= DIRECT_PACKET_MAX) ? (int)r : -1;
#endif
}

static int drain_net(Bridge *b, uint64_t now) {
    if (!b->sock_open || !b->sock_bound) return 0;

    // One byte past DIRECT_PACKET_MAX so oversize datagrams are detected and dropped on Linux too.
    uint8_t pkt[DIRECT_PACKET_MAX + 1];
    int n_iter = 0;
    for (; n_iter < MAX_NET_PER_ROUND; n_iter++) {
        struct sockaddr_in a;
        DirectLocal local;
        int r = recv_one(b, pkt, sizeof pkt, &a, &local, now);
        if (r == 0) return 0;
        if (b->fatal_sock) return 0;
        if (r < 0) continue;

        if (a.sin_family != AF_INET) continue;
        DirectAddr from = {.addr = ntohl(a.sin_addr.s_addr), .port = ntohs(a.sin_port)};
        if (b->has_peer && (from.addr != b->peer.addr || from.port != b->peer.port)) continue;

        b->in_rx = 1;
        b->rx_from = from;
        b->rx_local = local;
        direct_from_net(b->core, &from, pkt, (size_t)r, now);
        b->in_rx = 0;
        if (b->fatal_random || b->fatal_sock || direct_done(b->core)) return 0;
    }
    return 1;   // hit cap; more packets may still be queued
}

static int drain_game_in(Bridge *b, uint64_t now) {
    if (b->quitting) return 0;
#ifdef _WIN32
    int processed = 0;
    for (; processed < MAX_IN_PER_ROUND; processed++) {
        FrameSlot slot;
        int have = 0, eof = 0;
        AcquireSRWLockExclusive(&b->in_lock);
        if (b->in_count > 0) {
            slot = b->in_q[b->in_head];
            slot_used(&b->in_q[b->in_head]);
            b->in_head = (b->in_head + 1) % IN_QUEUE_CAP;
            b->in_count--;
            have = 1;
            WakeConditionVariable(&b->in_space_cv);
        } else {
            eof = b->in_eof;
        }
        ReleaseSRWLockExclusive(&b->in_lock);

        if (!have) {
            if (eof) begin_quit(b, now);
            return 0;
        }
        SprbFrame f = {.type = slot.type, .len = slot.len, .body = slot.data};
        dispatch_game_frame(b, &f, now);
        slot_used(&slot);
        if (b->fatal_random || b->fatal_sock || b->quitting || direct_done(b->core)) return 0;
    }
    return 1;
#else
    int processed = 0;
    for (;;) {
        size_t at = 0;
        SprbFrame f;
        int r = 0, invite = 0;
        while (processed < MAX_IN_PER_ROUND && (r = parse_game_frame(b->in_buf + at, b->in_have - at, &f)) > 0) {
            dispatch_game_frame(b, &f, now);
            invite |= holds_invite(f.type);
            at += (size_t)r;
            processed++;
            if (b->fatal_random || b->fatal_sock || b->quitting || direct_done(b->core)) break;
        }
        if (at) {
            memmove(b->in_buf, b->in_buf + at, b->in_have - at);
            b->in_have -= at;
            if (invite || b->in_have) sprd_wipe(b->in_buf + b->in_have, at);
        }
        if (r < 0) {
            b->in_eof = 1;
            begin_quit(b, now);
            return 0;
        }
        if (b->fatal_random || b->fatal_sock || b->quitting || direct_done(b->core)) return 0;
        if (processed >= MAX_IN_PER_ROUND) return 1;
        if (b->in_eof) {
            begin_quit(b, now);
            return 0;
        }

        if (b->in_have >= sizeof b->in_buf) {
            b->in_eof = 1;
            begin_quit(b, now);
            return 0;
        }
        ssize_t n = read(b->priv_in, b->in_buf + b->in_have, sizeof b->in_buf - b->in_have);
        if (n > 0) {
            b->in_have += (size_t)n;
            continue;
        }
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) return 0;
        b->in_eof = 1;
        begin_quit(b, now);
        return 0;
    }
#endif
}

static void check_pipe_out_health(Bridge *b, uint64_t now, uint64_t *block_deadline) {
    *block_deadline = UINT64_MAX;
#ifdef _WIN32
    AcquireSRWLockExclusive(&b->out_lock);
    int failed = b->out_failed;
    int writing = b->out_writing;
    uint64_t started = b->out_write_started;
    ReleaseSRWLockExclusive(&b->out_lock);

    if (failed) {
        begin_quit(b, now);
    } else if (writing && started) {
        if (now >= started && now - started >= PIPE_BLOCK_MS) {
            b->pipe_blocked = 1;
            begin_quit(b, now);
        } else {
            *block_deadline = started + PIPE_BLOCK_MS;
        }
    }
#else
    if (b->out_failed) {
        begin_quit(b, now);
    } else if (b->out_blocked_since) {
        if (now >= b->out_blocked_since && now - b->out_blocked_since >= PIPE_BLOCK_MS) {
            b->pipe_blocked = 1;
            begin_quit(b, now);
        } else {
            *block_deadline = b->out_blocked_since + PIPE_BLOCK_MS;
        }
    }
#endif
}

static uint32_t compute_wait_ms(Bridge *b, uint64_t now, uint64_t block_deadline, int more_work) {
    if (more_work) return 0;
    uint64_t next = direct_next(b->core);
    if (b->quitting && b->quit_deadline < next) next = b->quit_deadline;
    if (block_deadline < next) next = block_deadline;
    if (next == UINT64_MAX) return UINT32_MAX;
    if (next <= now) return 0;
    uint64_t delta = next - now;
    return delta > 60000u ? 60000u : (uint32_t)delta;
}

static void run_loop(Bridge *b) {
    for (;;) {
        uint64_t now = monotonic_ms();
        int in_more = drain_game_in(b, now);
        if (b->fatal_random || direct_done(b->core)) break;

        int net_more = drain_net(b, now);
        if (b->fatal_random || direct_done(b->core)) break;

        now = monotonic_ms();
        if (now >= direct_next(b->core)) direct_tick(b->core, now);
        if (b->fatal_random || direct_done(b->core)) break;

        if (b->fatal_sock) {
            emit_error_frame(b, SPRD_ERR_SOCKET);
            begin_quit(b, now);
            break;
        }

#ifndef _WIN32
        flush_pipe_out(b, now);
#endif
        uint64_t block_deadline = UINT64_MAX;
        check_pipe_out_health(b, now, &block_deadline);
        if (b->fatal_random || direct_done(b->core)) break;
        if (b->quitting && now >= b->quit_deadline) break;

        uint32_t wait_ms = compute_wait_ms(b, now, block_deadline, in_more || net_more);

#ifdef _WIN32
        // Check again for pending inbound frames/EOF before sleeping so no wakeup between drain and wait is missed.
        if (wait_ms > 0 && !b->quitting) {
            AcquireSRWLockExclusive(&b->in_lock);
            int pending = (b->in_count > 0 || b->in_eof);
            ReleaseSRWLockExclusive(&b->in_lock);
            if (pending) wait_ms = 0;
        }
        if (wait_ms == 0) continue;

        WSAEVENT evs[2];
        DWORD n_ev = 0;
        evs[n_ev++] = (WSAEVENT)b->wake_ev;
        int has_sock_ev = (b->sock_open && b->sock_bound && b->sock_ev != WSA_INVALID_EVENT);
        if (has_sock_ev) evs[n_ev++] = b->sock_ev;

        DWORD timeout = wait_ms == UINT32_MAX ? WSA_INFINITE : (DWORD)wait_ms;
        DWORD r = WSAWaitForMultipleEvents(n_ev, evs, FALSE, timeout, FALSE);
        if (has_sock_ev && (r == WSA_WAIT_EVENT_0 || r == WSA_WAIT_EVENT_0 + 1)) {
            WSANETWORKEVENTS ne;
            memset(&ne, 0, sizeof ne);
            if (WSAEnumNetworkEvents(b->sock, b->sock_ev, &ne) == 0 && (ne.lNetworkEvents & FD_READ)) {
                if (ne.iErrorCode[FD_READ_BIT]) record_sock_error(b, ne.iErrorCode[FD_READ_BIT], monotonic_ms());
            }
        }
#else
        if (wait_ms == 0) continue;
        struct pollfd pfds[3];
        nfds_t nfds = 0;
        int idx_in = -1, idx_sock = -1, idx_out = -1;

        if (!b->quitting && !b->in_eof) {
            idx_in = (int)nfds;
            pfds[nfds++] = (struct pollfd){.fd = b->priv_in, .events = POLLIN};
        }
        if (b->sock_open && b->sock_bound) {
            idx_sock = (int)nfds;
            pfds[nfds++] = (struct pollfd){.fd = b->sock, .events = POLLIN};
        }
        if (!b->out_failed && b->out_q.count > 0) {
            idx_out = (int)nfds;
            pfds[nfds++] = (struct pollfd){.fd = b->priv_out, .events = POLLOUT};
        }
        int timeout = wait_ms == UINT32_MAX ? -1 : (int)wait_ms;
        int pr = poll(pfds, nfds, timeout);
        if (pr < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (pr > 0) {
            if (idx_sock >= 0 && (pfds[idx_sock].revents & POLLNVAL)) {
                b->fatal_sock = 1;
            } else if (idx_sock >= 0 && (pfds[idx_sock].revents & POLLERR)) {
                // Consume queued socket error (e.g., ICMP) so poll does not busy-spin on POLLERR.
                int serr = 0;
                socklen_t slen = sizeof serr;
                if (getsockopt(b->sock, SOL_SOCKET, SO_ERROR, &serr, &slen) == 0 && serr)
                    record_sock_error(b, serr, monotonic_ms());
            }
            if (idx_out >= 0 && (pfds[idx_out].revents & (POLLERR | POLLHUP | POLLNVAL)))
                b->out_failed = 1;
            (void)idx_in;
        }
#endif
    }
}

static int flush_before_exit(Bridge *b) {
#ifdef _WIN32
    AcquireSRWLockExclusive(&b->out_lock);
    b->out_stop = 1;
    int failed = b->out_failed;
    WakeConditionVariable(&b->out_cv);
    ReleaseSRWLockExclusive(&b->out_lock);

    if (!failed && !b->pipe_blocked && !b->fatal_random && b->writer_th)
        return WaitForSingleObject(b->writer_th, OUT_FLUSH_MS) == WAIT_OBJECT_0;
    return 0;
#else
    if (b->out_failed || b->pipe_blocked || b->fatal_random) return 0;
    uint64_t end = monotonic_ms() + OUT_FLUSH_MS;
    while (b->out_q.count > 0 && !b->out_failed) {
        uint64_t now = monotonic_ms();
        flush_pipe_out(b, now);
        if (b->out_q.count == 0 || b->out_failed || now >= end) break;
        struct pollfd p = {.fd = b->priv_out, .events = POLLOUT};
        int r = poll(&p, 1, (int)(end - now));
        if (r <= 0 || (p.revents & (POLLERR | POLLHUP | POLLNVAL))) break;
    }
    return b->out_q.count == 0 && !b->out_failed;
#endif
}

int main(int argc, char **argv) {
    if (argc != 2 || strcmp(argv[1], SPRB_ARGUMENT) != 0) return 2;

    direct_sandbox_early();

    Bridge *b = calloc(1, sizeof *b);
    if (!b) return 1;
#ifdef _WIN32
    b->sock = INVALID_SOCKET;
    b->sock_ev = WSA_INVALID_EVENT;
    b->priv_in = INVALID_HANDLE_VALUE;
    b->priv_out = INVALID_HANDLE_VALUE;
    InitializeSRWLock(&b->in_lock);
    InitializeConditionVariable(&b->in_space_cv);
    InitializeSRWLock(&b->out_lock);
    InitializeConditionVariable(&b->out_cv);
#else
    b->sock = -1;
    b->priv_in = -1;
    b->priv_out = -1;
#endif

    if (!setup_pipes(b)) return 2;

#ifdef _WIN32
    WSADATA wd;
    if (WSAStartup(MAKEWORD(2, 2), &wd) != 0) return 1;
    b->wsa_started = 1;

    b->wake_ev = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (!b->wake_ev) return 1;

    b->reader_th = CreateThread(NULL, 0, reader_thread_main, b, 0, NULL);
    b->writer_th = CreateThread(NULL, 0, writer_thread_main, b, 0, NULL);
    if (!b->reader_th || !b->writer_th) ExitProcess(1);
#endif

    DirectIo io = {
        .user = b,
        .open = io_open,
        .packet = io_packet,
        .frame = io_frame,
        .random = io_random,
    };
    b->core = direct_new(&io, monotonic_ms());
    if (!b->core) {
        emit_error_frame(b, SPRB_ERR_INTERNAL);
        (void)flush_before_exit(b);
#ifdef _WIN32
        ExitProcess(1);
#else
        _Exit(1);
#endif
    }

    run_loop(b);

    // Free the UDP port right away, drain any final frame to the game, close pipes, and wipe keys.
    close_socket(b);
    int writer_done = flush_before_exit(b);

    int exit_code = b->fatal_random ? 1 : 0;
    direct_free(b->core);
    b->core = NULL;

#ifdef _WIN32
    // Never CloseHandle a synchronous pipe handle while another thread may still be blocked in ReadFile/WriteFile
    // on it (Windows blocks CloseHandle until the I/O finishes). ExitProcess tears down all threads and handles.
    if (writer_done && b->priv_out != INVALID_HANDLE_VALUE) CloseHandle(b->priv_out);
    if (b->wsa_started) WSACleanup();
    ExitProcess((UINT)exit_code);
#else
    (void)writer_done;
    if (b->priv_out >= 0) close(b->priv_out);
    if (b->priv_in >= 0) close(b->priv_in);
    free(b);
    _Exit(exit_code);
#endif
}
