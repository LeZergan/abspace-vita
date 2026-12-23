#include "net_offline.h"
#include <errno.h>
#include <limits.h>
#include <netdb.h>
#include <netinet/in.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <stdbool.h>
#include <pthread.h>
#include <time.h>
#include <sys/time.h>
#include <unistd.h>
#include <psp2/kernel/threadmgr.h>
#include <sys/socket.h>
#include <sys/types.h>

// This is an offline game port. Android's online services, ads, telemetry and
// remote configuration must fail promptly and cleanly rather than reaching into
// the emulator/console network HLE.  Pipes and poll are implemented at the end of
// this file.

int offline_socket(int domain, int type, int protocol) {
    (void)domain; (void)type; (void)protocol;
    errno = ENETUNREACH;
    return -1;
}

int offline_connect(int fd, const struct sockaddr *addr, socklen_t len) {
    (void)fd; (void)addr; (void)len;
    errno = ENETUNREACH;
    return -1;
}

int offline_bind(int fd, const struct sockaddr *addr, socklen_t len) {
    (void)fd; (void)addr; (void)len;
    errno = ENETUNREACH;
    return -1;
}

int offline_listen(int fd, int backlog) { (void)fd; (void)backlog; errno = ENOTSOCK; return -1; }
int offline_accept(int fd, struct sockaddr *addr, socklen_t *len) { (void)fd; (void)addr; (void)len; errno = ENOTSOCK; return -1; }
int offline_shutdown(int fd, int how) { (void)fd; (void)how; errno = ENOTSOCK; return -1; }

ssize_t offline_send(int fd, const void *buf, size_t len, int flags) {
    (void)fd; (void)buf; (void)len; (void)flags; errno = ENOTCONN; return -1;
}
ssize_t offline_sendto(int fd, const void *buf, size_t len, int flags,
                       const struct sockaddr *addr, socklen_t alen) {
    (void)fd; (void)buf; (void)len; (void)flags; (void)addr; (void)alen;
    errno = ENOTCONN; return -1;
}
ssize_t offline_sendmsg(int fd, const struct msghdr *msg, int flags) {
    (void)fd; (void)msg; (void)flags; errno = ENOTCONN; return -1;
}
ssize_t offline_recv(int fd, void *buf, size_t len, int flags) {
    (void)fd; (void)buf; (void)len; (void)flags; errno = ENOTCONN; return -1;
}
ssize_t offline_recvfrom(int fd, void *buf, size_t len, int flags,
                         struct sockaddr *addr, socklen_t *alen) {
    (void)fd; (void)buf; (void)len; (void)flags; (void)addr; (void)alen;
    errno = ENOTCONN; return -1;
}
ssize_t offline_recvmsg(int fd, struct msghdr *msg, int flags) {
    (void)fd; (void)msg; (void)flags; errno = ENOTCONN; return -1;
}
int offline_setsockopt(int fd, int level, int optname, const void *val, socklen_t len) {
    (void)fd; (void)level; (void)optname; (void)val; (void)len; errno = ENOTSOCK; return -1;
}
int offline_getsockopt(int fd, int level, int optname, void *val, socklen_t *len) {
    (void)fd; (void)level; (void)optname; (void)val; (void)len; errno = ENOTSOCK; return -1;
}
int offline_getpeername(int fd, struct sockaddr *addr, socklen_t *len) {
    (void)fd; (void)addr; (void)len; errno = ENOTCONN; return -1;
}
int offline_getsockname(int fd, struct sockaddr *addr, socklen_t *len) {
    (void)fd; (void)addr; (void)len; errno = ENOTSOCK; return -1;
}

int offline_getaddrinfo(const char *node, const char *service,
                        const struct addrinfo *hints, struct addrinfo **res) {
    (void)node; (void)service; (void)hints;
    if (res) *res = NULL;
    return EAI_NONAME;  // permanent failure: no resolver retry loops
}

struct hostent *offline_gethostbyname(const char *name) {
    (void)name;
    errno = ENETUNREACH;
    return NULL;
}

int offline_gethostname(char *name, size_t len) {
    const char host[] = "psvita";
    if (!name || len < sizeof(host)) {
        errno = ENAMETOOLONG;
        return -1;
    }
    memcpy(name, host, sizeof(host));
    return 0;
}

int offline_inet_pton(int af, const char *src, void *dst) {
    if (af != AF_INET) {
        errno = EAFNOSUPPORT;
        return -1;
    }
    if (!src || !dst) return 0;
    uint8_t out[4];
    const char *p = src;
    for (int i = 0; i < 4; i++) {
        if (*p < '0' || *p > '9') return 0;
        unsigned value = 0;
        int digits = 0;
        while (*p >= '0' && *p <= '9') {
            value = value * 10u + (unsigned)(*p - '0');
            if (++digits > 3 || value > 255u) return 0;
            p++;
        }
        out[i] = (uint8_t)value;
        if (i < 3) {
            if (*p != '.') return 0;
            p++;
        }
    }
    if (*p != '\0') return 0;
    memcpy(dst, out, 4);
    return 1;
}

const char *offline_inet_ntop(int af, const void *src, char *dst, socklen_t size) {
    if (af != AF_INET) {
        errno = EAFNOSUPPORT;
        return NULL;
    }
    if (!src || !dst) return NULL;
    const uint8_t *b = (const uint8_t*)src;
    char tmp[16];
    int n = snprintf(tmp, sizeof(tmp), "%u.%u.%u.%u", b[0], b[1], b[2], b[3]);
    if (n < 0 || (socklen_t)n + 1 > size) {
        errno = ENOSPC;
        return NULL;
    }
    memcpy(dst, tmp, (size_t)n + 1);
    return dst;
}

unsigned int offline_inet_addr(const char *cp) {
    struct in_addr in;
    if (!cp || offline_inet_pton(AF_INET, cp, &in) != 1) return INADDR_NONE;
    return in.s_addr;
}

// ---- pipe / poll -----------------------------------------------------------
// With no sockets the engine needs these for two things only: curl sleeps with
// poll(NULL, 0, ms), and Rovio's HTTP queue wakes its worker through a pipe.
// newlib's poll() creates a kernel epoll object per call and cannot watch pipes.

#define PIPE_FD_BASE 0x5000
#define PIPE_COUNT   16
#define PIPE_SIZE    1024
#define BIONIC_POLLIN   0x01
#define BIONIC_POLLOUT  0x04
#define BIONIC_POLLHUP  0x10
#define BIONIC_POLLNVAL 0x20
#define BIONIC_F_GETFL  3
#define BIONIC_F_SETFL  4
#define BIONIC_O_NONBLOCK 0x800

typedef struct {
    bool open[2];                   // [0] read end, [1] write end
    int flags[2];
    unsigned head, count;
    uint8_t data[PIPE_SIZE];
} local_pipe;

static local_pipe g_pipes[PIPE_COUNT];
static pthread_mutex_t g_pipe_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_pipe_cond = PTHREAD_COND_INITIALIZER;

bool offline_is_pipe(int fd) { return fd >= PIPE_FD_BASE && fd < PIPE_FD_BASE + PIPE_COUNT * 2; }

// Call with the lock held; NULL if that end is not open.
static local_pipe *pipe_get(int fd) {
    if (!offline_is_pipe(fd)) return NULL;
    local_pipe *p = &g_pipes[(fd - PIPE_FD_BASE) / 2];
    return p->open[fd & 1] ? p : NULL;
}

int offline_pipe(int fds[2]) {
    pthread_mutex_lock(&g_pipe_lock);
    for (int i = 0; i < PIPE_COUNT; i++) {
        if (g_pipes[i].open[0] || g_pipes[i].open[1]) continue;
        memset(&g_pipes[i], 0, sizeof(g_pipes[i]));
        g_pipes[i].open[0] = g_pipes[i].open[1] = true;
        fds[0] = PIPE_FD_BASE + i * 2;
        fds[1] = fds[0] + 1;
        pthread_mutex_unlock(&g_pipe_lock);
        return 0;
    }
    pthread_mutex_unlock(&g_pipe_lock);
    errno = EMFILE;
    return -1;
}

int offline_pipe_close(int fd) {
    pthread_mutex_lock(&g_pipe_lock);
    local_pipe *p = pipe_get(fd);
    if (p) p->open[fd & 1] = false;
    pthread_cond_broadcast(&g_pipe_cond);
    pthread_mutex_unlock(&g_pipe_lock);
    if (!p) { errno = EBADF; return -1; }
    return 0;
}

int offline_pipe_fcntl(int fd, int cmd, int arg) {
    int ret = 0;
    pthread_mutex_lock(&g_pipe_lock);
    local_pipe *p = pipe_get(fd);
    if (!p) { errno = EBADF; ret = -1; }
    else if (cmd == BIONIC_F_GETFL) ret = p->flags[fd & 1];
    else if (cmd == BIONIC_F_SETFL) p->flags[fd & 1] = arg;
    pthread_mutex_unlock(&g_pipe_lock);
    return ret;
}

ssize_t offline_read(int fd, void *buf, size_t len) {
    if (!offline_is_pipe(fd)) return read(fd, buf, len);
    pthread_mutex_lock(&g_pipe_lock);
    local_pipe *p;
    while ((p = pipe_get(fd)) && !p->count && p->open[1] && len) {
        if (p->flags[0] & BIONIC_O_NONBLOCK) {
            pthread_mutex_unlock(&g_pipe_lock);
            errno = EAGAIN;
            return -1;
        }
        pthread_cond_wait(&g_pipe_cond, &g_pipe_lock);
    }
    ssize_t n = -1;
    if (p) {
        for (n = 0; (size_t) n < len && p->count; n++) {
            ((uint8_t *) buf)[n] = p->data[p->head];
            p->head = (p->head + 1) % PIPE_SIZE;
            p->count--;
        }
        pthread_cond_broadcast(&g_pipe_cond);
    } else errno = EBADF;
    pthread_mutex_unlock(&g_pipe_lock);
    return n;
}

ssize_t offline_write(int fd, const void *buf, size_t len) {
    if (!offline_is_pipe(fd)) return write(fd, buf, len);
    pthread_mutex_lock(&g_pipe_lock);
    local_pipe *p;
    while ((p = pipe_get(fd)) && p->open[0] && p->count == PIPE_SIZE && len) {
        if (p->flags[1] & BIONIC_O_NONBLOCK) {
            pthread_mutex_unlock(&g_pipe_lock);
            errno = EAGAIN;
            return -1;
        }
        pthread_cond_wait(&g_pipe_cond, &g_pipe_lock);
    }
    ssize_t n = -1;
    if (!p) errno = EBADF;
    else if (!p->open[0]) errno = EPIPE;
    else {
        for (n = 0; (size_t) n < len && p->count < PIPE_SIZE; n++) {
            p->data[(p->head + p->count) % PIPE_SIZE] = ((const uint8_t *) buf)[n];
            p->count++;
        }
        pthread_cond_broadcast(&g_pipe_cond);
    }
    pthread_mutex_unlock(&g_pipe_lock);
    return n;
}

int offline_poll(bionic_pollfd *fds, unsigned long nfds, int timeout_ms) {
    if (nfds == 0 && timeout_ms >= 0) {         // plain sleep
        if (timeout_ms > 0) sceKernelDelayThread((SceUInt) timeout_ms * 1000u);
        return 0;
    }
    struct timespec deadline;
    if (timeout_ms > 0) {
        struct timeval tv;
        gettimeofday(&tv, NULL);
        long long ns = tv.tv_usec * 1000ll + (timeout_ms % 1000) * 1000000ll;
        deadline.tv_sec = tv.tv_sec + timeout_ms / 1000 + (time_t) (ns / 1000000000ll);
        deadline.tv_nsec = (long) (ns % 1000000000ll);
    }
    pthread_mutex_lock(&g_pipe_lock);
    int ready;
    bool expired = timeout_ms == 0;
    for (;;) {
        ready = 0;
        for (unsigned long i = 0; i < nfds; i++) {
            fds[i].revents = 0;
            if (fds[i].fd < 0) continue;        // ignored, per POSIX
            if (offline_is_pipe(fds[i].fd)) {
                local_pipe *p = pipe_get(fds[i].fd);
                if (!p) fds[i].revents = BIONIC_POLLNVAL;
                else if (!(fds[i].fd & 1)) {
                    if (p->count) fds[i].revents |= fds[i].events & BIONIC_POLLIN;
                    if (!p->open[1]) fds[i].revents |= BIONIC_POLLHUP;
                } else if (p->count < PIPE_SIZE) fds[i].revents |= fds[i].events & BIONIC_POLLOUT;
            } else {                            // regular files are always ready
                fds[i].revents = fds[i].events & (BIONIC_POLLIN | BIONIC_POLLOUT);
            }
            if (fds[i].revents) ready++;
        }
        if (ready || expired) break;
        if (timeout_ms < 0) pthread_cond_wait(&g_pipe_cond, &g_pipe_lock);
        else if (pthread_cond_timedwait(&g_pipe_cond, &g_pipe_lock, &deadline) != 0) expired = true;
    }
    pthread_mutex_unlock(&g_pipe_lock);
    return ready;
}
