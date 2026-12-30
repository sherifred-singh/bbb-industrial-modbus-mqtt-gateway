#include "gateway_config.h"
#include "ipc_protocol.h"
#include "modbus_rtu.h"
#include "ring_queue.h"
#include "storage_wal.h"

#include <errno.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

static volatile sig_atomic_t g_running = 1;

static void handle_sig(int sig)
{
    (void)sig;
    g_running = 0;
}

static int64_t now_utc_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return ((int64_t)ts.tv_sec * 1000LL) + ((int64_t)ts.tv_nsec / 1000000LL);
}

typedef struct {
    modbus_rtu_ctx_t mb;
    ring_queue_t     queue;
    storage_ctx_t    store;
    uint32_t         poll_ms;
    uint8_t          slave_count;
    char             wake_sock[128];
    char             stats_sock[128];
    pthread_mutex_t  stats_lock;
    uint64_t         poll_ok;
} collector_app_t;

static void *poller_thread(void *arg)
{
    collector_app_t *app = (collector_app_t *)arg;
    uint32_t seq = 1U;

    while (g_running) {
        for (uint8_t sid = 1U; sid <= app->slave_count && g_running; sid++) {
            uint16_t reg_val = 0U;
            modbus_status_t st = modbus_rtu_read_registers(
                &app->mb, sid, MODBUS_FC_READ_HOLDING_REGS, 0x0000U, 1U, &reg_val);

            telemetry_sample_t s = {
                .seq_no = seq++,
                .ts_utc_ms = now_utc_ms(),
                .slave_id = sid,
                .reg_addr = 0x0000U,
                .raw_value = reg_val,
                .quality = (st == MODBUS_OK) ? TELEM_QUALITY_OK :
                           (st == MODBUS_ERR_CRC ? TELEM_QUALITY_CRC_ERR : TELEM_QUALITY_TIMEOUT)
            };

            if (st == MODBUS_OK) {
                pthread_mutex_lock(&app->stats_lock);
                app->poll_ok++;
                pthread_mutex_unlock(&app->stats_lock);
                ring_queue_push(&app->queue, &s);
            }
        }
        struct timespec req = {
            .tv_sec = (time_t)(app->poll_ms / 1000U),
            .tv_nsec = (long)((app->poll_ms % 1000U) * 1000000UL)
        };
        nanosleep(&req, NULL);
    }

    ring_queue_request_shutdown(&app->queue);
    return NULL;
}

static void *writer_thread(void *arg)
{
    collector_app_t *app = (collector_app_t *)arg;
    telemetry_sample_t batch[32];

    while (g_running || app->queue.count > 0U) {
        size_t n = ring_queue_pop_batch(&app->queue, batch, 32U, 250U);
        if (n > 0U) {
            if (storage_insert_batch(&app->store, batch, n) == 0) {
                ipc_send_wakeup(app->wake_sock);
            }
        }
    }
    return NULL;
}

static void *ipc_server_thread(void *arg)
{
    collector_app_t *app = (collector_app_t *)arg;
    int sfd = ipc_open_stream_server(app->stats_sock);
    if (sfd < 0) {
        return NULL;
    }

    while (g_running) {
        struct pollfd pfd = { .fd = sfd, .events = POLLIN, .revents = 0 };
        if (poll(&pfd, 1, 100) <= 0) {
            continue;
        }
        int cfd = accept(sfd, NULL, NULL);
        if (cfd < 0) continue;

        ipc_request_t req;
        if (recv(cfd, &req, sizeof(req), 0) == (ssize_t)sizeof(req) &&
            req.magic == IPC_MAGIC_V1 && req.cmd == IPC_CMD_GET_STATS) {
            uint64_t pending = 0U, total = 0U;
            storage_get_counts(&app->store, &pending, &total);

            gateway_collector_stats_t resp;
            memset(&resp, 0, sizeof(resp));
            resp.magic = IPC_MAGIC_V1;
            pthread_mutex_lock(&app->stats_lock);
            resp.poll_ok = app->poll_ok;
            pthread_mutex_unlock(&app->stats_lock);
            resp.crc_errors = app->mb.crc_errors;
            resp.serial_timeouts = app->mb.timeouts;
            resp.queue_drops = app->queue.overflow_drops;
            resp.db_inserted = app->store.inserted_total;
            resp.db_pending = pending;
            resp.db_total = total;
            resp.db_evicted_acked = app->store.evicted_acked_total;
            resp.db_evicted_unacked = app->store.evicted_unacked_total;
            send(cfd, &resp, sizeof(resp), MSG_NOSIGNAL);
        }
        close(cfd);
    }

    close(sfd);
    unlink(app->stats_sock);
    return NULL;
}

static void print_usage(const char *prog)
{
    fprintf(stderr, "Usage: %s [-d dev] [-b baud] [-s db_path] [-m max_rows] [-p poll_ms] [-n slaves]\n", prog);
}

int main(int argc, char *argv[])
{
    const char *dev = "/dev/ttyS1";
    uint32_t baud = 9600U;
    const char *db_path = GATEWAY_DEFAULT_DB_PATH;
    uint64_t max_rows = GATEWAY_DEFAULT_MAX_DB_ROWS;
    uint32_t poll_ms = GATEWAY_DEFAULT_POLL_MS;
    uint8_t slaves = 1U;
    bool use_rs485 = true;

    int opt;
    while ((opt = getopt(argc, argv, "d:b:s:m:p:n:R")) != -1) {
        switch (opt) {
            case 'd': dev = optarg; break;
            case 'b': baud = (uint32_t)strtoul(optarg, NULL, 10); break;
            case 's': db_path = optarg; break;
            case 'm': max_rows = (uint64_t)strtoull(optarg, NULL, 10); break;
            case 'p': poll_ms = (uint32_t)strtoul(optarg, NULL, 10); break;
            case 'n': slaves = (uint8_t)strtoul(optarg, NULL, 10); break;
            case 'R': use_rs485 = false; break;
            default: print_usage(argv[0]); return 1;
        }
    }

    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = handle_sig;
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);

    collector_app_t app;
    memset(&app, 0, sizeof(app));
    app.poll_ms = poll_ms;
    app.slave_count = (slaves > 0U) ? slaves : 1U;
    snprintf(app.wake_sock, sizeof(app.wake_sock), "%s", GATEWAY_DEFAULT_WAKE_SOCK);
    snprintf(app.stats_sock, sizeof(app.stats_sock), "%s", GATEWAY_DEFAULT_IPC_SOCK);
    pthread_mutex_init(&app.stats_lock, NULL);

    if (ring_queue_init(&app.queue) != 0) {
        fprintf(stderr, "Failed to init ring queue\n");
        return 1;
    }
    if (storage_open(&app.store, db_path, max_rows) != 0) {
        fprintf(stderr, "Failed to open SQLite WAL DB: %s\n", db_path);
        ring_queue_destroy(&app.queue);
        return 1;
    }
    if (modbus_rtu_open(&app.mb, dev, baud, GATEWAY_DEFAULT_TIMEOUT_MS, use_rs485) != 0) {
        fprintf(stderr, "Failed to open Modbus serial device: %s (%s)\n", dev, strerror(errno));
        storage_close(&app.store);
        ring_queue_destroy(&app.queue);
        return 1;
    }

    printf("[collector] Started on %s (%u baud) -> %s\n", dev, baud, db_path);
    pthread_t t_poll, t_write, t_ipc;
    pthread_create(&t_poll, NULL, poller_thread, &app);
    pthread_create(&t_write, NULL, writer_thread, &app);
    pthread_create(&t_ipc, NULL, ipc_server_thread, &app);

    pthread_join(t_poll, NULL);
    pthread_join(t_write, NULL);
    pthread_join(t_ipc, NULL);

    modbus_rtu_close(&app.mb);
    storage_close(&app.store);
    ring_queue_destroy(&app.queue);
    pthread_mutex_destroy(&app.stats_lock);
    printf("[collector] Shutdown complete.\n");
    return 0;
}
