#ifndef ABSPACE_NET_OFFLINE_H
#define ABSPACE_NET_OFFLINE_H

#include <netdb.h>
#include <netinet/in.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/socket.h>
#include <sys/types.h>

int offline_socket(int domain, int type, int protocol);
int offline_connect(int fd, const struct sockaddr *addr, socklen_t len);
int offline_bind(int fd, const struct sockaddr *addr, socklen_t len);
int offline_listen(int fd, int backlog);
int offline_accept(int fd, struct sockaddr *addr, socklen_t *len);
int offline_shutdown(int fd, int how);
ssize_t offline_send(int fd, const void *buf, size_t len, int flags);
ssize_t offline_sendto(int fd, const void *buf, size_t len, int flags,
                       const struct sockaddr *addr, socklen_t alen);
ssize_t offline_sendmsg(int fd, const struct msghdr *msg, int flags);
ssize_t offline_recv(int fd, void *buf, size_t len, int flags);
ssize_t offline_recvfrom(int fd, void *buf, size_t len, int flags,
                         struct sockaddr *addr, socklen_t *alen);
ssize_t offline_recvmsg(int fd, struct msghdr *msg, int flags);
int offline_setsockopt(int fd, int level, int optname, const void *val, socklen_t len);
int offline_getsockopt(int fd, int level, int optname, void *val, socklen_t *len);
int offline_getpeername(int fd, struct sockaddr *addr, socklen_t *len);
int offline_getsockname(int fd, struct sockaddr *addr, socklen_t *len);
int offline_getaddrinfo(const char *node, const char *service,
                        const struct addrinfo *hints, struct addrinfo **res);
struct hostent *offline_gethostbyname(const char *name);
int offline_gethostname(char *name, size_t len);
int offline_inet_pton(int af, const char *src, void *dst);
const char *offline_inet_ntop(int af, const void *src, char *dst, socklen_t size);
unsigned int offline_inet_addr(const char *cp);

typedef struct { int fd; short events; short revents; } bionic_pollfd;
bool offline_is_pipe(int fd);
int offline_pipe(int fds[2]);
int offline_pipe_close(int fd);
int offline_pipe_fcntl(int fd, int cmd, int arg);
ssize_t offline_read(int fd, void *buf, size_t len);
ssize_t offline_write(int fd, const void *buf, size_t len);
int offline_poll(bionic_pollfd *fds, unsigned long nfds, int timeout_ms);

#endif
