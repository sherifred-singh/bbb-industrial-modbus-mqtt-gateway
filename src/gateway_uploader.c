#include "gateway_config.h"
#include "ipc_protocol.h"
#include "mqtt_client.h"
#include "storage_wal.h"

#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

static volatile sig_atomic_t g_running = 1;

static void handle_sig(int sig)
{
    (void)sig;
    g_running = 0;
}

static void drain_wake_socket(int wfd)
{
    if (wfd < 0) return;
    struct pollfd pfd = { .fd = wfd, .events = POLLIN, .revents = 0 };
    if (poll(&pfd, 1, 500) > 0) {
        uint8_t dummy[64];
        while (recv(wfd, dummy, sizeof(dummy), MSG_DONTWAIT) > 0) {}
    }
}

int main(int argc, char *argv[])
{
    const char *db_path = GATEWAY_DEFAULT_DB_PATH;
    const char *host = "127.0.0.1";
    uint16_t port = 1883U;
    const char *topic = "bbb/gateway/telemetry";

    int opt;
    while ((opt = getopt(argc, argv, "s:h:P:t:")) != -1) {
        switch (opt) {
            case 's': db_path = optarg; break;
            case 'h': host = optarg; break;
            case 'P': port = (uint16_t)strtoul(optarg, NULL, 10); break;
            case 't': topic = optarg; break;
            default:
                fprintf(stderr, "Usage: %s [-s db_path] [-h host] [-P port] [-t topic]\n", argv[0]);
                return 1;
        }
    }

    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = handle_sig;
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);

    storage_ctx_t store;
    if (storage_open(&store, db_path, GATEWAY_DEFAULT_MAX_DB_ROWS) != 0) {
        fprintf(stderr, "[uploader] Failed to open DB: %s\n", db_path);
        return 1;
    }

    int wfd = ipc_open_dgram_server(GATEWAY_DEFAULT_WAKE_SOCK);
    mqtt_client_t mqtt;
    mqtt_client_init(&mqtt, host, port, "bbb_edge_uploader", 30U, 1500U);

    uint32_t backoff_ms = 1000U;
    printf("[uploader] Syncing %s -> mqtt://%s:%u/%s\n", db_path, host, port, topic);

    while (g_running) {
        telemetry_sample_t batch[16];
        size_t n = 0U;
        if (storage_fetch_unacked(&store, batch, 16U, &n) != 0 || n == 0U) {
            if (mqtt.connected) {
                mqtt_client_ping(&mqtt);
            }
            drain_wake_socket(wfd);
            continue;
        }

        if (!mqtt.connected) {
            if (mqtt_client_connect(&mqtt) != MQTT_OK) {
                usleep(backoff_ms * 1000U);
                if (backoff_ms < 30000U) {
                    backoff_ms *= 2U;
                }
                continue;
            }
            backoff_ms = 1000U;
        }

        int64_t acked_ids[16];
        size_t acked_cnt = 0U;
        bool dup = false;

        for (size_t i = 0U; i < n && g_running; i++) {
            char payload[160];
            int plen = snprintf(payload, sizeof(payload),
                                "{\"seq\":%u,\"ts\":%lld,\"slave\":%u,\"reg\":%u,\"val\":%u}",
                                batch[i].seq_no,
                                (long long)batch[i].ts_utc_ms,
                                batch[i].slave_id,
                                batch[i].reg_addr,
                                batch[i].raw_value);
            if (plen <= 0) continue;

            if (mqtt_client_publish_qos1(&mqtt, topic, (const uint8_t *)payload, (size_t)plen, dup) == MQTT_OK) {
                acked_ids[acked_cnt++] = batch[i].db_id;
            } else {
                break; /* Network drop -> retry unacked rows after reconnect */
            }
        }

        if (acked_cnt > 0U) {
            storage_mark_acked(&store, acked_ids, acked_cnt);
        }
    }

    mqtt_client_disconnect(&mqtt);
    if (wfd >= 0) {
        close(wfd);
        unlink(GATEWAY_DEFAULT_WAKE_SOCK);
    }
    storage_close(&store);
    printf("[uploader] Shutdown complete.\n");
    return 0;
}
