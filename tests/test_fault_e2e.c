#define _XOPEN_SOURCE 600
#include "gateway_config.h"
#include "ipc_protocol.h"
#include "modbus_rtu.h"
#include "storage_wal.h"

#include <arpa/inet.h>
#include <assert.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>

typedef struct {
    int pty_fd;
    volatile int stop;
    volatile uint16_t reg_val;
} sim_slave_ctx_t;

typedef struct {
    int listen_fd;
    uint16_t port;
    volatile int stop;
    volatile uint64_t rx_publishes;
} sim_broker_ctx_t;

static void *slave_worker(void *arg)
{
    sim_slave_ctx_t *s = (sim_slave_ctx_t *)arg;
    uint8_t req[64];

    while (!s->stop) {
        struct pollfd pfd = { .fd = s->pty_fd, .events = POLLIN, .revents = 0 };
        if (poll(&pfd, 1, 20) <= 0) continue;
        ssize_t n = read(s->pty_fd, req, sizeof(req));
        if (n < 8) continue;

        uint16_t val = s->reg_val++;
        uint8_t rsp[7] = { req[0], req[1], 2U, (uint8_t)(val >> 8U), (uint8_t)(val & 0xFFU), 0U, 0U };
        uint16_t crc = modbus_crc16(rsp, 5U);
        rsp[5] = (uint8_t)(crc & 0xFFU);
        rsp[6] = (uint8_t)(crc >> 8U);
        ssize_t wn = write(s->pty_fd, rsp, sizeof(rsp));
        (void)wn;
    }
    return NULL;
}

static void *broker_worker(void *arg)
{
    sim_broker_ctx_t *b = (sim_broker_ctx_t *)arg;
    uint8_t buf[1024];

    while (!b->stop) {
        struct pollfd lpfd = { .fd = b->listen_fd, .events = POLLIN, .revents = 0 };
        if (poll(&lpfd, 1, 20) <= 0) continue;
        int cfd = accept(b->listen_fd, NULL, NULL);
        if (cfd < 0) continue;

        while (!b->stop) {
            struct pollfd cpfd = { .fd = cfd, .events = POLLIN, .revents = 0 };
            if (poll(&cpfd, 1, 20) <= 0) continue;
            ssize_t n = recv(cfd, buf, sizeof(buf), 0);
            if (n <= 0) break;

            uint8_t type = buf[0] & 0xF0U;
            if (type == 0x10U) {
                const uint8_t ack[4] = { 0x20U, 0x02U, 0x00U, 0x00U };
                send(cfd, ack, 4U, MSG_NOSIGNAL);
            } else if (type == 0x30U) {
                b->rx_publishes++;
                uint16_t tlen = ((uint16_t)buf[2] << 8U) | (uint16_t)buf[3];
                size_t pid_off = 4U + (size_t)tlen;
                uint8_t puback[4] = { 0x40U, 0x02U, buf[pid_off], buf[pid_off + 1U] };
                send(cfd, puback, 4U, MSG_NOSIGNAL);
            } else if (type == 0xC0U) {
                const uint8_t ping[2] = { 0xD0U, 0x00U };
                send(cfd, ping, 2U, MSG_NOSIGNAL);
            }
        }
        close(cfd);
    }
    return NULL;
}

static void clean_tmp(const char *db)
{
    char tmp[256];
    unlink(db);
    snprintf(tmp, sizeof(tmp), "%s-wal", db);
    unlink(tmp);
    snprintf(tmp, sizeof(tmp), "%s-shm", db);
    unlink(tmp);
    unlink(GATEWAY_DEFAULT_IPC_SOCK);
    unlink(GATEWAY_DEFAULT_WAKE_SOCK);
}

int main(void)
{
    printf("=== End-to-End Multi-Process Fault Recovery Test ===\n");

    const char *db_path = "/tmp/e2e_bbb_gw.db";
    clean_tmp(db_path);

    /* 1. Start virtual PTY Modbus slave */
    int pty_fd = posix_openpt(O_RDWR | O_NOCTTY);
    assert(pty_fd >= 0 && grantpt(pty_fd) == 0 && unlockpt(pty_fd) == 0);
    struct termios tio;
    assert(tcgetattr(pty_fd, &tio) == 0);
    tio.c_iflag &= ~(IGNBRK | BRKINT | PARMRK | ISTRIP | INLCR | IGNCR | ICRNL | IXON);
    tio.c_oflag &= ~OPOST;
    tio.c_lflag &= ~(ECHO | ECHONL | ICANON | ISIG | IEXTEN);
    assert(tcsetattr(pty_fd, TCSANOW, &tio) == 0);
    const char *pts_name = ptsname(pty_fd);
    assert(pts_name != NULL);

    sim_slave_ctx_t sim_s = { .pty_fd = pty_fd, .stop = 0, .reg_val = 100U };
    pthread_t th_slave;
    assert(pthread_create(&th_slave, NULL, slave_worker, &sim_s) == 0);

    /* 2. Start collector child while uploader is offline (network/uploader down) */
    pid_t col_pid = fork();
    assert(col_pid >= 0);
    if (col_pid == 0) {
        execl("./bin/gateway_collector", "gateway_collector",
              "-d", pts_name, "-b", "115200", "-s", db_path, "-p", "40", "-n", "1", "-R",
              (char *)NULL);
        _exit(127);
    }

    usleep(450000U); /* Allow ~10 frames buffered offline into SQLite WAL */

    gateway_collector_stats_t ipc_st;
    assert(ipc_query_stats(GATEWAY_DEFAULT_IPC_SOCK, &ipc_st) == 0);
    assert(ipc_st.db_inserted >= 5U && ipc_st.db_pending == ipc_st.db_inserted);
    printf("[PASS] Offline buffering verified via AF_UNIX IPC (pending=%llu)\n",
           (unsigned long long)ipc_st.db_pending);

    /* 3. Start local mock MQTT broker + uploader child */
    int lfd = socket(AF_INET, SOCK_STREAM, 0);
    int opt = 1;
    setsockopt(lfd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    assert(bind(lfd, (struct sockaddr *)&addr, sizeof(addr)) == 0 && listen(lfd, 4) == 0);
    socklen_t alen = sizeof(addr);
    assert(getsockname(lfd, (struct sockaddr *)&addr, &alen) == 0);

    sim_broker_ctx_t sim_b = { .listen_fd = lfd, .port = ntohs(addr.sin_port), .stop = 0 };
    pthread_t th_broker;
    assert(pthread_create(&th_broker, NULL, broker_worker, &sim_b) == 0);

    char port_arg[16];
    snprintf(port_arg, sizeof(port_arg), "%u", sim_b.port);

    pid_t up_pid = fork();
    assert(up_pid >= 0);
    if (up_pid == 0) {
        execl("./bin/gateway_uploader", "gateway_uploader",
              "-s", db_path, "-h", "127.0.0.1", "-P", port_arg, (char *)NULL);
        _exit(127);
    }

    usleep(350000U);
    assert(sim_b.rx_publishes >= 5U);

    /* 4. Simulate sudden SIGKILL crash of uploader while collector runs */
    assert(kill(up_pid, SIGKILL) == 0);
    waitpid(up_pid, NULL, 0);
    usleep(250000U); /* Collector keeps acquiring without disruption */

    /* Stop collector cleanly before final uploader drain check */
    kill(col_pid, SIGTERM);
    waitpid(col_pid, NULL, 0);

    /* 5. Respawn uploader (simulating systemd restart) and confirm 100% backlog drain */
    up_pid = fork();
    assert(up_pid >= 0);
    if (up_pid == 0) {
        execl("./bin/gateway_uploader", "gateway_uploader",
              "-s", db_path, "-h", "127.0.0.1", "-P", port_arg, (char *)NULL);
        _exit(127);
    }
    usleep(400000U);
    kill(up_pid, SIGTERM);
    waitpid(up_pid, NULL, 0);

    storage_ctx_t check_db;
    assert(storage_open(&check_db, db_path, 10000U) == 0);
    uint64_t rem_pending = 999U, total_rows = 0U;
    assert(storage_get_counts(&check_db, &rem_pending, &total_rows) == 0);
    storage_close(&check_db);

    assert(total_rows >= 8U && rem_pending == 0U && sim_b.rx_publishes >= total_rows);
    printf("[PASS] SIGKILL recovery & zero-loss WAL backlog drain verified (total=%llu, pending=%llu, pub=%llu)\n",
           (unsigned long long)total_rows, (unsigned long long)rem_pending, (unsigned long long)sim_b.rx_publishes);

    sim_s.stop = 1;
    sim_b.stop = 1;
    pthread_join(th_slave, NULL);
    pthread_join(th_broker, NULL);
    close(pty_fd);
    close(lfd);
    clean_tmp(db_path);
    return 0;
}
