// Live PlatChild mock EOS helper for tests/eos_bridge_test.c.
// Speaks runtime/platform/steam_bridge_proto.h over stdin/stdout and relays peer packets over 127.0.0.1 UDP.
// Zero EOS SDK code or internet traffic.
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <fcntl.h>
#include <io.h>
#include <windows.h>
typedef SOCKET MockSock;
#define MOCK_INVALID INVALID_SOCKET
#else
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <pthread.h>
#include <signal.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
typedef int MockSock;
#define MOCK_INVALID (-1)
#endif

#include "platform/steam_bridge_proto.h"

#define MOCK_HOST UINT64_C(0x454f530000000001)
#define MOCK_JOIN UINT64_C(0x454f530000000004)
#define MOCK_CODE "K7M9P4X2QRTB"
#define MOCK_UDP_MAGIC 0x534f454du   // "MEOS"
#define MOCK_HELLO 1
#define MOCK_ACCEPT 2
#define MOCK_DENY 3
#define MOCK_DATA 4
#define MOCK_BYE 5
#define MOCK_CMD_QUEUE 64

static int g_in_fd = -1;
static int g_out_fd = -1;

typedef struct {
    uint16_t type;
    uint32_t len;
    uint8_t body[SPRB_BODY_MAX];
} InCmd;

static struct {
#ifdef _WIN32
    CRITICAL_SECTION mu;
#else
    pthread_mutex_t mu;
#endif
    InCmd q[MOCK_CMD_QUEUE];
    unsigned head, count;
    int eof;
} inq;

static void q_init(void) {
#ifdef _WIN32
    InitializeCriticalSection(&inq.mu);
#else
    pthread_mutex_init(&inq.mu, NULL);
#endif
}
static void q_lock(void) {
#ifdef _WIN32
    EnterCriticalSection(&inq.mu);
#else
    pthread_mutex_lock(&inq.mu);
#endif
}
static void q_unlock(void) {
#ifdef _WIN32
    LeaveCriticalSection(&inq.mu);
#else
    pthread_mutex_unlock(&inq.mu);
#endif
}

static uint64_t mock_now_ms(void) {
#ifdef _WIN32
    return GetTickCount64();
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
#endif
}

static void mock_sleep_ms(unsigned ms) {
#ifdef _WIN32
    Sleep(ms);
#else
    struct timespec ts = {(time_t)(ms / 1000u), (long)((ms % 1000u) * 1000000u)};
    nanosleep(&ts, NULL);
#endif
}

static int setup_pipes(void) {
#ifdef _WIN32
    if (_setmode(_fileno(stdin), _O_BINARY) < 0 || _setmode(_fileno(stdout), _O_BINARY) < 0) return 0;
    HANDLE h_in = NULL, h_out = NULL, proc = GetCurrentProcess();
    if (!DuplicateHandle(proc, GetStdHandle(STD_INPUT_HANDLE), proc, &h_in, 0, FALSE, DUPLICATE_SAME_ACCESS)) return 0;
    if (!DuplicateHandle(proc, GetStdHandle(STD_OUTPUT_HANDLE), proc, &h_out, 0, FALSE, DUPLICATE_SAME_ACCESS)) {
        CloseHandle(h_in);
        return 0;
    }
    g_in_fd = _open_osfhandle((intptr_t)h_in, _O_RDONLY | _O_BINARY);
    g_out_fd = _open_osfhandle((intptr_t)h_out, _O_WRONLY | _O_BINARY);
    if (g_in_fd < 0 || g_out_fd < 0) return 0;
    int nul_in = _open("NUL", _O_RDONLY), nul_out = _open("NUL", _O_WRONLY);
    if (nul_in < 0 || nul_out < 0) return 0;
    int ok = _dup2(nul_in, 0) == 0 && _dup2(nul_out, 1) == 0;
    _close(nul_in);
    _close(nul_out);
    return ok;
#else
    signal(SIGPIPE, SIG_IGN);
    g_in_fd = fcntl(STDIN_FILENO, F_DUPFD_CLOEXEC, 3);
    g_out_fd = fcntl(STDOUT_FILENO, F_DUPFD_CLOEXEC, 3);
    if (g_in_fd < 0 || g_out_fd < 0) return 0;
    int nul_in = open("/dev/null", O_RDONLY), nul_out = open("/dev/null", O_WRONLY);
    if (nul_in < 0 || nul_out < 0) return 0;
    int ok = dup2(nul_in, STDIN_FILENO) >= 0 && dup2(nul_out, STDOUT_FILENO) >= 0;
    close(nul_in);
    close(nul_out);
    return ok;
#endif
}

static long read_pipe(uint8_t *buf, size_t cap) {
#ifdef _WIN32
    return _read(g_in_fd, buf, (unsigned)cap);
#else
    for (;;) {
        ssize_t r = read(g_in_fd, buf, cap);
        if (r < 0 && errno == EINTR) continue;
        return (long)r;
    }
#endif
}

static int write_all(const uint8_t *buf, size_t len) {
    size_t sent = 0;
    while (sent < len) {
#ifdef _WIN32
        int r = _write(g_out_fd, buf + sent, (unsigned)(len - sent));
#else
        ssize_t r = write(g_out_fd, buf + sent, len - sent);
        if (r < 0 && errno == EINTR) continue;
#endif
        if (r <= 0) return 0;
        sent += (size_t)r;
    }
    return 1;
}

static void reader_loop(void) {
    uint8_t buf[2 * SPRB_FRAME_MAX];
    size_t have = 0;
    for (;;) {
        long n = read_pipe(buf + have, sizeof buf - have);
        if (n <= 0 || (size_t)n > sizeof buf - have) break;
        have += (size_t)n;
        size_t at = 0;
        SprbFrame f;
        int r;
        while ((r = sprb_next(buf + at, have - at, 0, &f)) > 0) {
            q_lock();
            if (inq.count < MOCK_CMD_QUEUE) {
                InCmd *slot = &inq.q[(inq.head + inq.count++) % MOCK_CMD_QUEUE];
                slot->type = f.type;
                slot->len = f.len;
                if (f.len) memcpy(slot->body, f.body, f.len);
            }
            q_unlock();
            at += (size_t)r;
        }
        if (r < 0) break;
        memmove(buf, buf + at, have - at);
        have -= at;
    }
    q_lock();
    inq.eof = 1;
    q_unlock();
}

#ifdef _WIN32
static DWORD WINAPI reader_thread(LPVOID arg) { (void)arg; reader_loop(); return 0; }
#else
static void *reader_thread(void *arg) { (void)arg; reader_loop(); return NULL; }
#endif

static int pop_cmd(InCmd *out) {
    q_lock();
    if (inq.count) {
        *out = inq.q[inq.head];
        inq.head = (inq.head + 1) % MOCK_CMD_QUEUE;
        inq.count--;
        q_unlock();
        return 1;
    }
    int eof = inq.eof;
    q_unlock();
    return eof ? -1 : 0;
}

static int emit_ack(uint64_t self) {
    uint8_t out[SPRB_FRAME_MAX];
    uint32_t n = sprb_put_u64(out, SPRB_HELLO_ACK, self);
    return n && write_all(out, n);
}

static int emit_code(const char *code) {
    uint8_t out[SPRB_FRAME_MAX];
    uint32_t n = sprb_put_code(out, SPRB_LOBBY_CODE, code);
    return n && write_all(out, n);
}

static int emit_state(uint32_t epoch, uint64_t owner, const uint64_t slots[4]) {
    uint8_t out[SPRB_FRAME_MAX];
    SprbLobby s = {.epoch = epoch, .mode = SPRB_LOBBY_INVITE, .owner_id = owner, .slot_count = SPRB_SLOTS};
    memcpy(s.slots, slots, sizeof s.slots);
    uint32_t n = sprb_put_lobby(out, &s);
    return n && write_all(out, n);
}

static int emit_recv(uint64_t from, const void *data, uint32_t len) {
    uint8_t out[SPRB_FRAME_MAX];
    uint32_t n = sprb_put_data(out, SPRB_RECV_MSG, from, data, len);
    return n && write_all(out, n);
}

static int emit_err(uint32_t code) {
    uint8_t out[SPRB_FRAME_MAX];
    uint32_t n = sprb_put_error(out, code);
    return n && write_all(out, n);
}

static int emit_gone(void) {
    uint8_t out[SPRB_FRAME_MAX];
    uint32_t n = sprb_put(out, SPRB_LOBBY_GONE, NULL, 0);
    return n && write_all(out, n);
}

static int parse_hex16(const char *s, uint8_t out[16]) {
    if (!s || strlen(s) != 32) return 0;
    for (int i = 0; i < 16; i++) {
        unsigned v = 0;
        for (int j = 0; j < 2; j++) {
            char c = s[i * 2 + j];
            unsigned d;
            if (c >= '0' && c <= '9') d = (unsigned)(c - '0');
            else if (c >= 'a' && c <= 'f') d = (unsigned)(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') d = (unsigned)(c - 'A' + 10);
            else return 0;
            v = (v << 4) | d;
        }
        out[i] = (uint8_t)v;
    }
    return 1;
}

static int parse_ports(const char *s, uint16_t *a, uint16_t *b) {
    if (!s) return 0;
    unsigned long p0 = 0, p1 = 0;
    char *end = NULL;
    p0 = strtoul(s, &end, 10);
    if (!end || *end != ',' || !p0 || p0 > 65535) return 0;
    p1 = strtoul(end + 1, &end, 10);
    if (!end || *end != 0 || !p1 || p1 > 65535 || p0 == p1) return 0;
    *a = (uint16_t)p0;
    *b = (uint16_t)p1;
    return 1;
}

static MockSock open_udp(uint16_t port) {
    MockSock s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == MOCK_INVALID) return MOCK_INVALID;
#ifdef _WIN32
    u_long nb = 1;
    ioctlsocket(s, FIONBIO, &nb);
    DWORD ttl = 1;
    setsockopt(s, IPPROTO_IP, IP_TTL, (const char *)&ttl, sizeof ttl);
#else
    int fl = fcntl(s, F_GETFL, 0);
    if (fl >= 0) fcntl(s, F_SETFL, fl | O_NONBLOCK);
    int ttl = 1;
    setsockopt(s, IPPROTO_IP, IP_TTL, &ttl, sizeof ttl);
#endif
    struct sockaddr_in sa = {0};
    sa.sin_family = AF_INET;
    sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    sa.sin_port = htons(port);
    if (bind(s, (struct sockaddr *)&sa, sizeof sa) != 0) {
#ifdef _WIN32
        closesocket(s);
#else
        close(s);
#endif
        return MOCK_INVALID;
    }
    return s;
}

typedef struct {
    MockSock sock;
    uint16_t peer_port;
    uint8_t token[16];
    int host;
    const char *fault;
    uint64_t self;
    uint64_t slots[4];
    uint32_t epoch;
    int active;
    int joined;
    int fault_fired;
    int allowed_set;
    uint64_t allowed[3];
    uint32_t allowed_count;
    uint64_t last_state_ms;
    uint64_t last_hello_ms;
    char want_code[SPRB_CODE_LEN + 1];
} MockEos;

static void udp_send(const MockEos *m, uint8_t kind, uint32_t epoch, const void *payload, uint32_t len) {
    uint8_t buf[32 + SPRB_DATA_MAX];
    if (len > SPRB_DATA_MAX) return;
    sprb_w32(buf, MOCK_UDP_MAGIC);
    memcpy(buf + 4, m->token, 16);
    buf[20] = kind;
    buf[21] = buf[22] = buf[23] = 0;
    sprb_w32(buf + 24, epoch);
    sprb_w32(buf + 28, len);
    if (len) memcpy(buf + 32, payload, len);

    struct sockaddr_in to = {0};
    to.sin_family = AF_INET;
    to.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    to.sin_port = htons(m->peer_port);
    sendto(m->sock, (const char *)buf, (int)(32 + len), 0, (struct sockaddr *)&to, sizeof to);
}

static void make_v2_pkt(uint8_t *out, uint32_t epoch, uint16_t src, uint16_t dst, uint8_t bcast,
                        const void *body, uint32_t blen) {
    out[0] = 0x53;
    out[1] = (uint8_t)(0x20u | (bcast ? 1u : 0u));
    out[2] = (uint8_t)(src >> 8); out[3] = (uint8_t)src;
    out[4] = (uint8_t)(dst >> 8); out[5] = (uint8_t)dst;
    out[6] = (uint8_t)(blen >> 8); out[7] = (uint8_t)blen;
    out[8] = (uint8_t)(epoch >> 24); out[9] = (uint8_t)(epoch >> 16);
    out[10] = (uint8_t)(epoch >> 8); out[11] = (uint8_t)epoch;
    if (blen) memcpy(out + 12, body, blen);
}

static int inject_fault(MockEos *m) {
    if (m->fault_fired || !strcmp(m->fault, "none")) return 1;
    m->fault_fired = 1;
    if (!strcmp(m->fault, "stale")) {
        uint8_t pkt[32];
        make_v2_pkt(pkt, m->epoch > 1 ? m->epoch - 1 : 99, 49152, 49152, 0, "stale", 5);
        return emit_recv(MOCK_HOST, pkt, 17);
    }
    if (!strcmp(m->fault, "port")) {
        uint8_t pkt[32];
        make_v2_pkt(pkt, m->epoch, 49152, 12345, 0, "badp", 4);
        return emit_recv(MOCK_HOST, pkt, 16);
    }
    if (!strcmp(m->fault, "broadcast")) {
        uint8_t pkt[32];
        make_v2_pkt(pkt, m->epoch, 49152, 49152, 1, "bcast", 5);
        return emit_recv(MOCK_HOST, pkt, 17);
    }
    if (!strcmp(m->fault, "oversize")) {
        uint8_t raw[SPRB_HEADER + 8 + SPRB_DATA_MAX + 16];
        memset(raw, 0, sizeof raw);
        sprb_w32(raw, SPRB_MAGIC);
        sprb_w16(raw + 4, SPRB_VERSION);
        sprb_w16(raw + 6, SPRB_RECV_MSG);
        sprb_w32(raw + 8, 8 + SPRB_DATA_MAX + 4);
        return write_all(raw, sizeof raw);
    }
    if (!strcmp(m->fault, "malformed")) {
        uint8_t bad[12] = {0xde, 0xad, 0xbe, 0xef, 1, 0, 0x83, 0, 0, 0, 0, 0};
        return write_all(bad, sizeof bad);
    }
    if (!strcmp(m->fault, "badver")) {
        uint8_t bad[12];
        sprb_w32(bad, SPRB_MAGIC);
        sprb_w16(bad + 4, 99);
        sprb_w16(bad + 6, SPRB_LOBBY_GONE);
        sprb_w32(bad + 8, 0);
        return write_all(bad, sizeof bad);
    }
    if (!strcmp(m->fault, "remap")) {
        uint64_t bad_slots[4] = {MOCK_HOST, MOCK_JOIN, 0, 0};
        return emit_state(m->epoch, MOCK_HOST, bad_slots);
    }
    if (!strcmp(m->fault, "backepoch")) {
        return emit_state(m->epoch > 1 ? m->epoch - 1 : 1, MOCK_HOST, m->slots);
    }
    if (!strcmp(m->fault, "evict")) {
        uint64_t gone[4] = {MOCK_HOST, 0, 0, 0};
        return emit_state(m->epoch + 1, MOCK_HOST, gone);
    }
    if (!strcmp(m->fault, "flood")) {
        uint8_t pkt[32];
        make_v2_pkt(pkt, m->epoch, 49152, 49152, 0, "fl", 2);
        for (int i = 0; i < 1024; i++)
            if (!emit_recv(MOCK_HOST, pkt, 14)) return 0;
        return 1;
    }
    return 1;
}

static int pump_udp(MockEos *m) {
    uint8_t buf[64 + SPRB_DATA_MAX];
    for (;;) {
        struct sockaddr_in from = {0};
#ifdef _WIN32
        int flen = sizeof from;
#else
        socklen_t flen = sizeof from;
#endif
        int n = recvfrom(m->sock, (char *)buf, (int)sizeof buf, 0, (struct sockaddr *)&from, &flen);
        if (n <= 0) break;
        if (n < 32) continue;
        if (from.sin_addr.s_addr != htonl(INADDR_LOOPBACK) || ntohs(from.sin_port) != m->peer_port) continue;
        if (sprb_r32(buf) != MOCK_UDP_MAGIC || memcmp(buf + 4, m->token, 16) != 0) continue;
        uint8_t kind = buf[20];
        uint32_t ep = sprb_r32(buf + 24);
        uint32_t plen = sprb_r32(buf + 28);
        if ((size_t)n != 32 + plen) continue;

        if (m->host && m->active) {
            if (kind == MOCK_HELLO && plen == SPRB_CODE_LEN) {
                if (!strcmp(m->fault, "full")) {
                    uint8_t code = SPRB_ERR_FULL;
                    udp_send(m, MOCK_DENY, 0, &code, 1);
                } else if (memcmp(buf + 32, MOCK_CODE, SPRB_CODE_LEN) != 0) {
                    uint8_t code = SPRB_ERR_BAD_CODE;
                    udp_send(m, MOCK_DENY, 0, &code, 1);
                } else {
                    if (!m->joined) {
                        m->joined = 1;
                        m->epoch = 2;
                        m->slots[3] = MOCK_JOIN;   // sparse slot 3 -> 10.240.0.5
                    }
                    uint8_t payload[32];
                    for (int i = 0; i < 4; i++) sprb_w64(payload + i * 8, m->slots[i]);
                    udp_send(m, MOCK_ACCEPT, m->epoch, payload, 32);
                    if (!emit_state(m->epoch, MOCK_HOST, m->slots)) return 0;
                    m->last_state_ms = mock_now_ms();
                }
            } else if (kind == MOCK_DATA && m->joined && plen > 0) {
                if (!emit_recv(MOCK_JOIN, buf + 32, plen)) return 0;
            } else if (kind == MOCK_BYE && m->joined) {
                m->joined = 0;
                m->slots[3] = 0;
                m->epoch++;
                if (!emit_state(m->epoch, MOCK_HOST, m->slots)) return 0;
                m->last_state_ms = mock_now_ms();
            }
        } else if (!m->host && m->active) {
            if (kind == MOCK_DENY && plen == 1) {
                emit_err(buf[32]);
                return 0;
            } else if (kind == MOCK_ACCEPT && plen == 32 && !m->joined) {
                if (!strcmp(m->fault, "code_to_joiner")) {
                    emit_code(MOCK_CODE);
                    return 0;
                }
                m->joined = 1;
                m->epoch = ep;
                for (int i = 0; i < 4; i++) m->slots[i] = sprb_r64(buf + 32 + i * 8);
                if (!emit_state(m->epoch, MOCK_HOST, m->slots)) return 0;
                m->last_state_ms = mock_now_ms();
            } else if (kind == MOCK_DATA && m->joined && plen > 0) {
                if (plen == 7 && memcmp(buf + 32, "trigger", 7) == 0) {
                    if (!inject_fault(m)) return 0;
                } else {
                    if (!emit_recv(MOCK_HOST, buf + 32, plen)) return 0;
                }
            } else if (kind == MOCK_BYE && m->joined) {
                emit_gone();
                return 0;
            }
        }
    }
    return 1;
}

static int handle_cmd(MockEos *m, const InCmd *c) {
    switch (c->type) {
    case SPRB_HELLO:
        if (!strcmp(m->fault, "bad_config")) { emit_err(SPRB_ERR_BAD_CONFIG); return -1; }
        if (!strcmp(m->fault, "no_eos")) { emit_err(SPRB_ERR_NO_EOS); return -1; }
        if (!strcmp(m->fault, "no_relay")) { emit_err(SPRB_ERR_NO_RELAY); return -1; }
        if (!strcmp(m->fault, "code_before_hello")) {
            emit_code(MOCK_CODE);
            return -1;
        }
        return emit_ack(m->self) ? 1 : -1;
    case SPRB_CREATE_LOBBY: {
        uint32_t mode = sprb_r32(c->body), members = sprb_r32(c->body + 4);
        if (!m->host || m->active || mode != SPRB_LOBBY_INVITE || members != SPRB_SLOTS) return -1;
        m->active = 1;
        m->epoch = 1;
        m->slots[0] = MOCK_HOST;
        m->last_state_ms = mock_now_ms();
        if (!strcmp(m->fault, "state_before_code")) {
            emit_state(m->epoch, MOCK_HOST, m->slots);
            return -1;
        }
        if (!strcmp(m->fault, "bad_code_char")) {
            uint8_t raw[SPRB_HEADER + SPRB_CODE_LEN];
            sprb_w32(raw, SPRB_MAGIC);
            sprb_w16(raw + 4, SPRB_VERSION);
            sprb_w16(raw + 6, SPRB_LOBBY_CODE);
            sprb_w32(raw + 8, SPRB_CODE_LEN);
            memcpy(raw + SPRB_HEADER, "K7M9I4X2QRTB", SPRB_CODE_LEN);   // 'I' is forbidden
            write_all(raw, sizeof raw);
            return -1;
        }
        if (!strcmp(m->fault, "bad_code_len")) {
            uint8_t raw[SPRB_HEADER + 6];
            sprb_w32(raw, SPRB_MAGIC);
            sprb_w16(raw + 4, SPRB_VERSION);
            sprb_w16(raw + 6, SPRB_LOBBY_CODE);
            sprb_w32(raw + 8, 6);
            memcpy(raw + SPRB_HEADER, "K7M9P4", 6);
            write_all(raw, sizeof raw);
            return -1;
        }
        if (!strcmp(m->fault, "dup_code")) {
            uint8_t out[2 * SPRB_FRAME_MAX];
            uint32_t n = sprb_put_code(out, SPRB_LOBBY_CODE, MOCK_CODE);
            n += sprb_put_code(out + n, SPRB_LOBBY_CODE, MOCK_CODE);
            write_all(out, n);
            return -1;
        }
        if (!emit_code(MOCK_CODE)) return -1;
        return emit_state(m->epoch, MOCK_HOST, m->slots) ? 1 : -1;
    }
    case SPRB_JOIN_CODE: {
        if (m->host || m->active || c->len != SPRB_CODE_LEN) return -1;
        memcpy(m->want_code, c->body, SPRB_CODE_LEN);
        m->want_code[SPRB_CODE_LEN] = 0;
        m->active = 1;
        m->last_hello_ms = 0;
        return 1;
    }
    case SPRB_SET_ALLOWED_PEERS: {
        SprbFrame f = {c->type, c->len, c->body};
        uint32_t ep = 0, cnt = 0;
        if (!sprb_get_allowed(&f, &ep, m->allowed, &cnt)) return -1;
        m->allowed_count = cnt;
        m->allowed_set = 1;
        return 1;
    }
    case SPRB_SEND_UNRELIABLE: {
        if (!m->active || c->len <= 8) return 1;
        if (!m->host && c->len == 8 + 12 + 7 && memcmp(c->body + 8 + 12, "trigger", 7) == 0) {
            return inject_fault(m) ? 1 : -1;
        }
        uint64_t to = sprb_r64(c->body);
        int ok = 0;
        for (uint32_t i = 0; i < m->allowed_count; i++)
            if (m->allowed[i] == to) ok = 1;
        if (ok) udp_send(m, MOCK_DATA, m->epoch, c->body + 8, c->len - 8);
        return 1;
    }
    case SPRB_LEAVE_LOBBY:
        if (m->active) udp_send(m, MOCK_BYE, m->epoch, NULL, 0);
        m->active = 0;
        return 1;
    case SPRB_SHUTDOWN:
        if (!strcmp(m->fault, "hang")) {
            for (;;) mock_sleep_ms(100);
        }
        if (m->active) udp_send(m, MOCK_BYE, m->epoch, NULL, 0);
        return 0;
    default:
        return -1;
    }
}

int main(int argc, char **argv) {
    if (argc != 2 || strcmp(argv[1], SPRB_ARGUMENT) != 0) return 2;
    if (!setup_pipes()) return 3;

#ifdef _WIN32
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return 4;
#endif

    const char *role = getenv("SPR_TEST_ROLE");
    const char *ports = getenv("SPR_TEST_PORTS");
    const char *room = getenv("SPR_TEST_ROOM");
    const char *fault = getenv("SPR_TEST_FAULT");
    if (!role || !ports || !room) return 5;
    if (!fault) fault = "none";

    uint16_t p0 = 0, p1 = 0;
    if (!parse_ports(ports, &p0, &p1)) return 6;

    MockEos m = {0};
    m.host = !strcmp(role, "host");
    m.self = m.host ? MOCK_HOST : MOCK_JOIN;
    m.fault = fault;
    m.peer_port = m.host ? p1 : p0;
    if (!parse_hex16(room, m.token)) return 7;
    m.sock = open_udp(m.host ? p0 : p1);
    if (m.sock == MOCK_INVALID) return 8;

    q_init();
#ifdef _WIN32
    HANDLE th = CreateThread(NULL, 0, reader_thread, NULL, 0, NULL);
    if (!th) return 9;
    CloseHandle(th);
#else
    pthread_t th;
    if (pthread_create(&th, NULL, reader_thread, NULL) != 0) return 9;
    pthread_detach(th);
#endif

    int running = 1;
    while (running) {
        InCmd cmd;
        int r = pop_cmd(&cmd);
        if (r < 0) break;
        if (r > 0) {
            int hr = handle_cmd(&m, &cmd);
            if (hr <= 0) break;
        }
        if (!pump_udp(&m)) break;
        uint64_t now = mock_now_ms();
        if (!m.host && m.active && !m.joined && now - m.last_hello_ms >= 50) {
            m.last_hello_ms = now;
            udp_send(&m, MOCK_HELLO, 0, m.want_code, SPRB_CODE_LEN);
        }
        if (m.active && (m.host || m.joined) && now - m.last_state_ms >= 100) {
            if (!emit_state(m.epoch, MOCK_HOST, m.slots)) break;
            m.last_state_ms = now;
        }
        mock_sleep_ms(2);
    }

#ifdef _WIN32
    closesocket(m.sock);
    WSACleanup();
    _Exit(0);
#else
    close(m.sock);
    _exit(0);
#endif
}
