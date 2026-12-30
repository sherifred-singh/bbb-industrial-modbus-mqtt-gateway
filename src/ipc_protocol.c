#include "ipc_protocol.h"
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

static int set_nonblock(int fd)
{
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0) return -1;
    return fcntl(fd, F_SETFL, flags | O_NONBLOCK);
}

static void init_un_addr(struct sockaddr_un *addr, const char *path)
{
    memset(addr, 0, sizeof(*addr));
    addr->sun_family = AF_UNIX;
    snprintf(addr->sun_path, sizeof(addr->sun_path), "%s", path);
}

int ipc_send_wakeup(const char *sock_path)
{
    if (sock_path == NULL) return -1;
    int fd = socket(AF_UNIX, SOCK_DGRAM, 0);
    if (fd < 0) return -1;

    struct sockaddr_un addr;
    init_un_addr(&addr, sock_path);
    ipc_request_t req = { .magic = IPC_MAGIC_V1, .cmd = IPC_CMD_WAKEUP };
    ssize_t rc = sendto(fd, &req, sizeof(req), MSG_DONTWAIT,
                        (const struct sockaddr *)&addr, sizeof(addr));
    close(fd);
    return (rc == (ssize_t)sizeof(req)) ? 0 : -1;
}

int ipc_open_dgram_server(const char *sock_path)
{
    if (sock_path == NULL) return -1;
    unlink(sock_path);
    int fd = socket(AF_UNIX, SOCK_DGRAM, 0);
    if (fd < 0) return -1;

    struct sockaddr_un addr;
    init_un_addr(&addr, sock_path);
    if (bind(fd, (const struct sockaddr *)&addr, sizeof(addr)) != 0) {
        close(fd);
        return -1;
    }
    set_nonblock(fd);
    return fd;
}

int ipc_open_stream_server(const char *sock_path)
{
    if (sock_path == NULL) return -1;
    unlink(sock_path);
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return -1;

    struct sockaddr_un addr;
    init_un_addr(&addr, sock_path);
    if (bind(fd, (const struct sockaddr *)&addr, sizeof(addr)) != 0 ||
        listen(fd, 4) != 0) {
        close(fd);
        return -1;
    }
    set_nonblock(fd);
    return fd;
}

int ipc_query_stats(const char *sock_path, gateway_collector_stats_t *out_stats)
{
    if (sock_path == NULL || out_stats == NULL) return -1;
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return -1;

    struct sockaddr_un addr;
    init_un_addr(&addr, sock_path);
    if (connect(fd, (const struct sockaddr *)&addr, sizeof(addr)) != 0) {
        close(fd);
        return -1;
    }

    ipc_request_t req = { .magic = IPC_MAGIC_V1, .cmd = IPC_CMD_GET_STATS };
    if (send(fd, &req, sizeof(req), MSG_NOSIGNAL) != (ssize_t)sizeof(req)) {
        close(fd);
        return -1;
    }

    struct pollfd pfd = { .fd = fd, .events = POLLIN, .revents = 0 };
    if (poll(&pfd, 1, 500) <= 0) {
        close(fd);
        return -1;
    }
    ssize_t n = recv(fd, out_stats, sizeof(*out_stats), 0);
    close(fd);
    if (n != (ssize_t)sizeof(*out_stats) || out_stats->magic != IPC_MAGIC_V1) {
        return -1;
    }
    return 0;
}
